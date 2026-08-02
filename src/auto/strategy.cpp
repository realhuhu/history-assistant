#include "strategy.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>

namespace history {

namespace {

DecisionType parseDecisionType(const QString &type) {
    if (type == "pick") return DecisionType::Pick;
    if (type == "faction") return DecisionType::RerollFaction;
    if (type == "stroke") return DecisionType::RerollStroke;
    return DecisionType::Restart;
}

QStringList jsonStringArray(const QJsonArray &array) {
    QStringList result;
    result.reserve(array.size());
    for (const QJsonValue &value: array) result.append(value.isNull() ? QString() : value.toString());
    return result;
}

} // namespace

bool Strategy::load(const QString &path, QString *error) {
    loaded_ = false;
    decisions_.clear();
    targetStates_.clear();
    bucketHeroes_.clear();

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
    if (root.value("schemaVersion").toInt() != 1) {
        if (error) *error = "不支持的策略schemaVersion";
        return false;
    }
    const QJsonObject assumptions = root.value("assumptions").toObject();
    if (assumptions.value("mode").toString() != "normal" ||
        assumptions.value("targetLineups").toInt() != 323 ||
        assumptions.value("rerolls").toInt() != 2) {
        if (error) *error = "策略假设不符合普通模式/323阵容/两次重转";
        return false;
    }
    const QJsonArray rerollActions = assumptions.value("rerollActions").toArray();
    if (rerollActions.contains("full")) {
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
    for (int stroke = 1; stroke <= 4; ++stroke) strokeText_.insert(stroke, strokes.value(QString::number(stroke)).toString());

    const QJsonObject heroes = root.value("heroes").toObject();
    for (auto iterator = heroes.begin(); iterator != heroes.end(); ++iterator) {
        const QJsonObject hero = iterator.value().toObject();
        const QString name = hero.value("name").toString(iterator.key());
        const QString faction = hero.value("faction").toString();
        const int stroke = hero.value("stroke").toInt();
        if (!name.isEmpty() && !faction.isEmpty() && stroke >= 1 && stroke <= 4) {
            bucketHeroes_[faction + "#" + QString::number(stroke)].append(name);
        }
    }
    if (heroes.size() < 1000 || bucketHeroes_.size() != 80) {
        if (error) *error = QString("候选人物字典不完整：heroes=%1，buckets=%2")
                .arg(heroes.size()).arg(bucketHeroes_.size());
        return false;
    }

    const QJsonArray targets = root.value("targets").toArray();
    targetCount_ = targets.size();
    if (targetCount_ != 323) {
        if (error) *error = QString("目标阵容数量异常：%1").arg(targetCount_);
        return false;
    }
    for (const QJsonValue &value: targets) {
        const QStringList lineup = jsonStringArray(value.toObject().value("slots").toArray());
        if (lineup.size() != 6 || lineup.contains(QString())) {
            if (error) *error = "目标阵容存在空位置";
            return false;
        }
        targetStates_.insert(stateKey(lineup), true);
    }

    const QJsonObject strategy = root.value("strategy").toObject();
    expectedWheelsPerActualSuccess_ = strategy.value("expectedWheelsPerActualSuccess").toDouble();
    const QJsonArray states = strategy.value("states").toArray();
    policyStateCount_ = states.size();
    for (const QJsonValue &stateValue: states) {
        const QJsonObject state = stateValue.toObject();
        const QString stateName = state.value("key").toString();
        const int tokens = state.value("tokens").toInt(-1);
        if (stateName.isEmpty() || tokens < 0 || tokens > 2) {
            if (error) *error = "策略状态键或剩余重转数无效";
            return false;
        }
        const QJsonObject stateDecisions = state.value("decisions").toObject();
        for (auto iterator = stateDecisions.begin(); iterator != stateDecisions.end(); ++iterator) {
            const QJsonObject value = iterator.value().toObject();
            Decision decision;
            decision.type = parseDecisionType(value.value("type").toString());
            decision.hero = value.value("hero").toString();
            decision.position = value.value("position").toInt(-1);
            decision.positionName = value.value("positionName").toString();
            decision.remainingTargets = value.value("remainingTargets").toInt();
            if (decision.type == DecisionType::Pick &&
                (decision.hero.isEmpty() || decision.position < 0 || decision.position >= 6)) {
                if (error) *error = "策略选人动作缺少人物或位置";
                return false;
            }
            decisions_.insert(lookupKey(stateName, tokens, iterator.key()), decision);
        }
    }

    metadata_ = QJsonObject{
            {"schemaVersion", root.value("schemaVersion")},
            {"sources", root.value("sources")},
            {"assumptions", assumptions},
            {"targetCount", targetCount_},
            {"policyStateCount", policyStateCount_},
            {"decisionCount", decisions_.size()},
            {"expectedWheelsPerActualSuccess", expectedWheelsPerActualSuccess_}
    };
    loaded_ = true;
    return true;
}

bool Strategy::isLoaded() const {
    return loaded_;
}

Decision Strategy::decide(const QStringList &lineup, int tokensRemaining,
                          const QString &faction, int stroke) const {
    if (!loaded_ || lineup.size() != 6 || tokensRemaining < 0 || tokensRemaining > 2) return {};
    const QString key = lookupKey(stateKey(lineup), tokensRemaining,
                                  faction + "#" + QString::number(stroke));
    return decisions_.value(key, Decision{});
}

bool Strategy::isTargetLineup(const QStringList &lineup) const {
    return lineup.size() == 6 && targetStates_.contains(stateKey(lineup));
}

QString Strategy::stateKey(const QStringList &lineup) const {
    QStringList values = lineup;
    while (values.size() < 6) values.append(QString());
    for (QString &value: values) if (value.isEmpty()) value = "_";
    return values.mid(0, 6).join('|');
}

QStringList Strategy::positions() const { return positions_; }
QStringList Strategy::factions() const { return factions_; }
QString Strategy::strokeText(int stroke) const { return strokeText_.value(stroke); }
QStringList Strategy::bucketHeroes(const QString &faction, int stroke) const {
    return bucketHeroes_.value(faction + "#" + QString::number(stroke));
}
int Strategy::targetCount() const { return targetCount_; }
int Strategy::policyStateCount() const { return policyStateCount_; }
double Strategy::expectedWheelsPerActualSuccess() const { return expectedWheelsPerActualSuccess_; }
QJsonObject Strategy::metadata() const { return metadata_; }

QString Strategy::lookupKey(const QString &state, int tokens, const QString &bucket) {
    return state + QChar(0x1f) + QString::number(tokens) + QChar(0x1f) + bucket;
}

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
