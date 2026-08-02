#ifndef HISTORY_AUTO_STRATEGY_H
#define HISTORY_AUTO_STRATEGY_H

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <array>
#include <vector>

namespace history {

enum class DecisionType {
    Restart,
    Pick,
    RerollFaction,
    RerollStroke
};

struct Decision {
    DecisionType type = DecisionType::Restart;
    QString hero;
    int position = -1;
    QString positionName;
    int remainingTargets = 0;
};

struct RerollParameters {
    double firstMinGain = 1.0;
    double lastMinGain = 1.0;
};

class Strategy {
public:
    bool load(const QString &path, int level = 0, QString *error = nullptr);

    bool isLoaded() const;
    bool setRerollParameters(double firstMinGain, double lastMinGain,
                             QString *error = nullptr);
    RerollParameters rerollParameters() const;
    Decision decide(const QStringList &lineup, int tokensRemaining,
                    const QString &faction, int stroke) const;
    bool isTargetLineup(const QStringList &lineup) const;

    QStringList positions() const;
    QStringList factions() const;
    QString strokeText(int stroke) const;
    QStringList bucketHeroes(const QString &faction, int stroke) const;
    int level() const;
    int targetCount() const;
    QString targetDescription() const;
    QJsonObject metadata() const;

private:
    struct Hero {
        QString name;
        int faction = -1;
        int stroke = 0;
    };

    struct Target {
        std::array<int, 6> heroes{};
    };

    bool lineupIds(const QStringList &lineup, std::array<int, 6> *ids) const;

    bool loaded_ = false;
    int level_ = 0;
    QStringList positions_;
    QStringList factions_;
    QHash<int, QString> strokeText_;
    QHash<QString, QStringList> bucketHeroes_;
    QHash<QString, int> heroIds_;
    QVector<Hero> heroes_;
    QVector<Target> targets_;
    std::vector<std::array<int, 6>> targetKeys_;
    QJsonObject metadata_;
    RerollParameters rerollParameters_;
};

QString decisionTypeName(DecisionType type);

} // namespace history

#endif // HISTORY_AUTO_STRATEGY_H
