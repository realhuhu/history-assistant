#include "strategy.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>

#include <algorithm>
#include <cmath>

namespace history {

namespace {

QStringList jsonStringArray(const QJsonArray &array) {
    QStringList result;
    result.reserve(array.size());
    for (const QJsonValue &value: array) result.append(value.toString());
    return result;
}

struct ActionMass {
    qint64 mass = 0;
    qint64 nextValue = 0;
    int count = 0;
    int hero = -1;
    int position = -1;
    int bucket = -1;
};

quint64 actionKey(int bucket, int position, int hero) {
    return (static_cast<quint64>(bucket) << 32) |
           (static_cast<quint64>(position) << 24) |
           static_cast<quint32>(hero);
}

} // namespace

bool Strategy::load(const QString &path, int level, QString *error) {
    loaded_ = false;
    level_ = level;
    positions_.clear();
    factions_.clear();
    strokeText_.clear();
    bucketHeroes_.clear();
    heroIds_.clear();
    heroes_.clear();
    targets_.clear();
    targetKeys_.clear();
    metadata_ = {};
    rerollParameters_ = {};

    if (level < 0 || level > 2) {
        if (error) *error = "level 必须是 0、1 或 2";
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = "无法读取策略文件：" + path;
        return false;
    }
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        if (error) *error = "策略JSON无效：" + parseError.errorString();
        return false;
    }
    const QJsonObject root = document.object();
    if (root.value("schemaVersion").toInt() != 2) {
        if (error) *error = "不支持的策略schemaVersion（当前版本需要 schema 2）";
        return false;
    }
    const QJsonObject assumptions = root.value("assumptions").toObject();
    if (assumptions.value("mode").toString() != "normal" ||
        assumptions.value("rerolls").toInt() != 2) {
        if (error) *error = "策略假设不符合普通模式/两次重转";
        return false;
    }
    if (assumptions.value("rerollActions").toArray().contains("full")) {
        if (error) *error = "策略包含界面不存在的整轮重转";
        return false;
    }

    positions_ = jsonStringArray(root.value("positions").toArray());
    factions_ = jsonStringArray(root.value("factions").toArray());
    if (positions_.size() != 6 || factions_.size() != 20) {
        if (error) *error = "策略位置或阵营数量异常";
        return false;
    }
    const QJsonObject strokes = root.value("strokeText").toObject();
    for (int stroke = 1; stroke <= 4; ++stroke) {
        const QString text = strokes.value(QString::number(stroke)).toString();
        if (text.isEmpty()) {
            if (error) *error = "策略笔画分组不完整";
            return false;
        }
        strokeText_.insert(stroke, text);
    }

    const QJsonArray heroes = root.value("heroes").toArray();
    heroes_.reserve(heroes.size());
    for (int heroId = 0; heroId < heroes.size(); ++heroId) {
        const QJsonArray encoded = heroes[heroId].toArray();
        if (encoded.size() != 3) {
            if (error) *error = QString("人物索引 %1 编码无效").arg(heroId);
            return false;
        }
        Hero hero{encoded[0].toString(), encoded[1].toInt(-1), encoded[2].toInt()};
        if (hero.name.isEmpty() || hero.faction < 0 || hero.faction >= factions_.size() ||
            hero.stroke < 1 || hero.stroke > 4 || heroIds_.contains(hero.name)) {
            if (error) *error = QString("人物索引 %1 内容无效").arg(heroId);
            return false;
        }
        heroIds_.insert(hero.name, heroId);
        heroes_.append(hero);
        bucketHeroes_[factions_[hero.faction] + "#" + QString::number(hero.stroke)].append(hero.name);
    }
    if (heroes_.size() < 1000 || bucketHeroes_.size() != 80) {
        if (error) *error = QString("候选人物字典不完整：heroes=%1，buckets=%2")
                .arg(heroes_.size()).arg(bucketHeroes_.size());
        return false;
    }

    const QJsonArray encodedTargets = root.value("targets").toArray();
    targets_.reserve(encodedTargets.size());
    targetKeys_.reserve(static_cast<size_t>(encodedTargets.size()));
    for (int targetIndex = 0; targetIndex < encodedTargets.size(); ++targetIndex) {
        const QJsonArray encoded = encodedTargets[targetIndex].toArray();
        if (encoded.size() != 8) {
            if (error) *error = QString("目标阵容 %1 编码无效").arg(targetIndex + 1);
            return false;
        }
        const int minimumLevel = encoded[6].toInt(-1);
        const int probability = encoded[7].toInt();
        if (minimumLevel < 0 || minimumLevel > 2 ||
            (probability != 50 && probability != 10 && probability != 3)) {
            if (error) *error = QString("目标阵容 %1 概率档无效").arg(targetIndex + 1);
            return false;
        }
        if (minimumLevel > level_) continue;

        Target target;
        for (int position = 0; position < 6; ++position) {
            const int heroId = encoded[position].toInt(-1);
            if (heroId < 0 || heroId >= heroes_.size()) {
                if (error) *error = QString("目标阵容 %1 人物索引越界").arg(targetIndex + 1);
                return false;
            }
            target.heroes[static_cast<size_t>(position)] = heroId;
        }
        std::array<int, 6> unique = target.heroes;
        std::sort(unique.begin(), unique.end());
        if (std::adjacent_find(unique.begin(), unique.end()) != unique.end()) {
            if (error) *error = QString("目标阵容 %1 存在重复人物").arg(targetIndex + 1);
            return false;
        }
        targets_.append(target);
        targetKeys_.push_back(target.heroes);
    }
    std::sort(targetKeys_.begin(), targetKeys_.end());
    if (std::adjacent_find(targetKeys_.begin(), targetKeys_.end()) != targetKeys_.end()) {
        if (error) *error = "策略包含重复目标阵容";
        return false;
    }

    const QJsonObject levelMetadata = assumptions.value("levels").toObject()
            .value(QString::number(level_)).toObject();
    const int expectedTargets = levelMetadata.value("targetLineups").toInt(-1);
    if (expectedTargets != targets_.size()) {
        if (error) *error = QString("level %1 目标数量异常：expected=%2，actual=%3")
                .arg(level_).arg(expectedTargets).arg(targets_.size());
        return false;
    }
    const QJsonObject strategy = root.value("strategy").toObject();
    if (strategy.value("algorithm").toString() != "compatible-target-next-value-v4") {
        if (error) *error = "不支持的策略算法";
        return false;
    }
    const QJsonObject pickValueByLevel = strategy.value("pickValueByLevel").toObject();
    if (pickValueByLevel.value("0").toString() != "compatible-target-count" ||
        pickValueByLevel.value("1").toString() != "compatible-target-count" ||
        pickValueByLevel.value("2").toString() != "one-step expected compatible-target-count") {
        if (error) *error = "策略选人价值函数元数据无效";
        return false;
    }
    const QJsonObject levelParameters = strategy.value("rerollParameters").toObject()
            .value("defaultsByLevel").toObject().value(QString::number(level_)).toObject();
    if (!setRerollParameters(
                levelParameters.value("firstMinGain").toDouble(-1),
                levelParameters.value("lastMinGain").toDouble(-1), error)) {
        return false;
    }

    metadata_ = QJsonObject{
            {"schemaVersion", 2},
            {"projectVersion", root.value("projectVersion")},
            {"sources", root.value("sources")},
            {"selectedLevel", level_},
            {"targetCount", targets_.size()},
            {"targetDescription", targetDescription()},
            {"heroCount", heroes_.size()},
            {"algorithm", "compatible-target-next-value-v4"},
            {"rerollParameters", QJsonObject{
                    {"firstMinGain", rerollParameters_.firstMinGain},
                    {"lastMinGain", rerollParameters_.lastMinGain}
            }}
    };
    loaded_ = true;
    return true;
}

bool Strategy::lineupIds(const QStringList &lineup, std::array<int, 6> *ids) const {
    if (!ids || lineup.size() != 6) return false;
    for (int position = 0; position < 6; ++position) {
        if (lineup[position].isEmpty()) {
            (*ids)[static_cast<size_t>(position)] = -1;
            continue;
        }
        const auto iterator = heroIds_.constFind(lineup[position]);
        if (iterator == heroIds_.cend()) return false;
        (*ids)[static_cast<size_t>(position)] = iterator.value();
    }
    return true;
}

Decision Strategy::decide(const QStringList &lineup, int tokensRemaining,
                          const QString &faction, int stroke) const {
    if (!loaded_ || tokensRemaining < 0 || tokensRemaining > 2 || stroke < 1 || stroke > 4) return {};
    const int factionIndex = factions_.indexOf(faction);
    if (factionIndex < 0) return {};
    std::array<int, 6> selectedHeroes{};
    if (!lineupIds(lineup, &selectedHeroes)) return {};

    QVector<int> openPositions;
    for (int position = 0; position < 6; ++position) {
        if (selectedHeroes[static_cast<size_t>(position)] < 0) openPositions.append(position);
    }

    QHash<quint64, int> actionIndexes;
    QVector<ActionMass> actions;
    QVector<QVector<int>> targetsByAction;
    for (int targetIndex = 0; targetIndex < targets_.size(); ++targetIndex) {
        const Target &target = targets_[targetIndex];
        bool compatible = true;
        for (int position = 0; position < 6; ++position) {
            const int selected = selectedHeroes[static_cast<size_t>(position)];
            if (selected >= 0 && selected != target.heroes[static_cast<size_t>(position)]) {
                compatible = false;
                break;
            }
        }
        if (!compatible) continue;
        for (int position: openPositions) {
            const int heroId = target.heroes[static_cast<size_t>(position)];
            const Hero &hero = heroes_[heroId];
            const int bucket = hero.faction * 4 + hero.stroke - 1;
            const quint64 key = actionKey(bucket, position, heroId);
            auto iterator = actionIndexes.constFind(key);
            int actionIndex;
            if (iterator == actionIndexes.cend()) {
                actionIndex = actions.size();
                actionIndexes.insert(key, actionIndex);
                ActionMass action;
                action.hero = heroId;
                action.position = position;
                action.bucket = bucket;
                actions.append(action);
                targetsByAction.append(QVector<int>{});
            } else {
                actionIndex = iterator.value();
            }
            ActionMass &mass = actions[actionIndex];
            ++mass.mass;
            ++mass.count;
            targetsByAction[actionIndex].append(targetIndex);
        }
    }

    // Level 2 has 366k possible target lineups. Raw compatible-target mass is
    // useful, but it can prefer a pick whose remaining targets are concentrated
    // in buckets that are unlikely to be drawn next. For each action, calculate
    // the expected best compatible mass after one uniformly random next bucket.
    // The factor 1/79 is common to all actions and therefore omitted.
    const bool useNextValue = level_ == 2 && openPositions.size() > 1;
    if (useNextValue) {
        QVector<int> nextCounts(actions.size(), 0);
        QVector<int> touchedActions;
        touchedActions.reserve(actions.size());
        for (int firstIndex = 0; firstIndex < actions.size(); ++firstIndex) {
            const ActionMass &first = actions[firstIndex];
            for (int targetIndex: targetsByAction[firstIndex]) {
                const Target &target = targets_[targetIndex];
                for (int nextPosition: openPositions) {
                    if (nextPosition == first.position) continue;
                    const int nextHero = target.heroes[static_cast<size_t>(nextPosition)];
                    const Hero &hero = heroes_[nextHero];
                    const int nextBucket = hero.faction * 4 + hero.stroke - 1;
                    if (nextBucket == first.bucket) continue;
                    const int nextIndex = actionIndexes.value(
                            actionKey(nextBucket, nextPosition, nextHero), -1);
                    if (nextIndex < 0) continue;
                    if (nextCounts[nextIndex]++ == 0) touchedActions.append(nextIndex);
                }
            }

            std::array<int, 80> bestNextByBucket{};
            for (int nextIndex: touchedActions) {
                const ActionMass &next = actions[nextIndex];
                int &best = bestNextByBucket[static_cast<size_t>(next.bucket)];
                best = std::max(best, nextCounts[nextIndex]);
                nextCounts[nextIndex] = 0;
            }
            touchedActions.clear();
            qint64 nextValue = 0;
            for (int value: bestNextByBucket) nextValue += value;
            actions[firstIndex].nextValue = nextValue;
        }
    }

    std::array<ActionMass, 80> bestByBucket{};
    for (const ActionMass &candidate: actions) {
        ActionMass &current = bestByBucket[static_cast<size_t>(candidate.bucket)];
        const qint64 candidateValue = useNextValue ? candidate.nextValue : candidate.mass;
        const qint64 currentValue = useNextValue ? current.nextValue : current.mass;
        const bool better = candidateValue > currentValue ||
                            (candidateValue == currentValue && candidate.mass > current.mass) ||
                            (candidateValue == currentValue && candidate.mass == current.mass &&
                             candidate.count > current.count) ||
                            (candidateValue == currentValue && candidate.mass == current.mass &&
                             candidate.count == current.count &&
                             (current.hero < 0 || heroes_[candidate.hero].name < heroes_[current.hero].name)) ||
                            (candidateValue == currentValue && candidate.mass == current.mass &&
                             candidate.count == current.count &&
                             candidate.hero == current.hero && candidate.position < current.position);
        if (better) current = candidate;
    }

    const int currentBucket = factionIndex * 4 + stroke - 1;
    const ActionMass &pick = bestByBucket[static_cast<size_t>(currentBucket)];
    qint64 factionMass = 0;
    for (int candidateFaction = 0; candidateFaction < factions_.size(); ++candidateFaction) {
        if (candidateFaction == factionIndex) continue;
        factionMass += bestByBucket[static_cast<size_t>(candidateFaction * 4 + stroke - 1)].mass;
    }
    qint64 strokeMass = 0;
    for (int candidateStroke = 1; candidateStroke <= 4; ++candidateStroke) {
        if (candidateStroke == stroke) continue;
        strokeMass += bestByBucket[static_cast<size_t>(factionIndex * 4 + candidateStroke - 1)].mass;
    }

    // Compare averages without floating point: faction has 19 alternatives,
    // stroke has 3. A concrete pick wins ties and conserves the reroll token.
    const qint64 factionScaled = factionMass * 3;
    const qint64 strokeScaled = strokeMass * 19;
    const qint64 pickScaled = pick.mass * 57;
    const double minimumGain = tokensRemaining == 2
                               ? rerollParameters_.firstMinGain
                               : rerollParameters_.lastMinGain;
    const long double minimumPickMass = static_cast<long double>(pickScaled) * minimumGain;
    if (tokensRemaining > 0 && factionScaled > minimumPickMass && factionScaled >= strokeScaled) {
        Decision decision;
        decision.type = DecisionType::RerollFaction;
        return decision;
    }
    if (tokensRemaining > 0 && strokeScaled > minimumPickMass && strokeScaled > factionScaled) {
        Decision decision;
        decision.type = DecisionType::RerollStroke;
        return decision;
    }
    if (pick.hero >= 0) {
        Decision decision;
        decision.type = DecisionType::Pick;
        decision.hero = heroes_[pick.hero].name;
        decision.position = pick.position;
        decision.positionName = positions_[pick.position];
        decision.remainingTargets = pick.count;
        return decision;
    }
    return {};
}

bool Strategy::isTargetLineup(const QStringList &lineup) const {
    std::array<int, 6> ids{};
    return loaded_ && lineupIds(lineup, &ids) &&
           std::binary_search(targetKeys_.cbegin(), targetKeys_.cend(), ids);
}

bool Strategy::isLoaded() const { return loaded_; }
bool Strategy::setRerollParameters(double firstMinGain, double lastMinGain, QString *error) {
    if (!std::isfinite(firstMinGain) || !std::isfinite(lastMinGain) ||
        firstMinGain < 0 || firstMinGain > 100 || lastMinGain < 0 || lastMinGain > 100) {
        if (error) *error = "重转收益倍率必须是 0 到 100 之间的有限数值";
        return false;
    }
    rerollParameters_.firstMinGain = firstMinGain;
    rerollParameters_.lastMinGain = lastMinGain;
    if (!metadata_.isEmpty()) {
        metadata_.insert("rerollParameters", QJsonObject{
                {"firstMinGain", firstMinGain}, {"lastMinGain", lastMinGain}
        });
    }
    return true;
}
RerollParameters Strategy::rerollParameters() const { return rerollParameters_; }
QStringList Strategy::positions() const { return positions_; }
QStringList Strategy::factions() const { return factions_; }
QString Strategy::strokeText(int stroke) const { return strokeText_.value(stroke); }
QStringList Strategy::bucketHeroes(const QString &faction, int stroke) const {
    return bucketHeroes_.value(faction + "#" + QString::number(stroke));
}
int Strategy::level() const { return level_; }
int Strategy::targetCount() const { return targets_.size(); }

QString Strategy::targetDescription() const {
    if (level_ == 0) return "50%千秋万代";
    if (level_ == 1) return "50%或10%千秋万代";
    return "任一可能千秋万代（50%/10%/3%）";
}

QJsonObject Strategy::metadata() const { return metadata_; }

QString decisionTypeName(DecisionType type) {
    switch (type) {
        case DecisionType::Pick: return "pick";
        case DecisionType::RerollFaction: return "faction";
        case DecisionType::RerollStroke: return "stroke";
        case DecisionType::Restart: return "restart";
    }
    return "restart";
}

} // namespace history
