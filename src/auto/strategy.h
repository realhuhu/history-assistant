#ifndef HISTORY_AUTO_STRATEGY_H
#define HISTORY_AUTO_STRATEGY_H

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>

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

class Strategy {
public:
    bool load(const QString &path, QString *error = nullptr);

    bool isLoaded() const;
    Decision decide(const QStringList &lineup, int tokensRemaining,
                    const QString &faction, int stroke) const;
    bool isTargetLineup(const QStringList &lineup) const;
    QString stateKey(const QStringList &lineup) const;

    QStringList positions() const;
    QStringList factions() const;
    QString strokeText(int stroke) const;
    QStringList bucketHeroes(const QString &faction, int stroke) const;
    int targetCount() const;
    int policyStateCount() const;
    double expectedWheelsPerActualSuccess() const;
    QJsonObject metadata() const;

private:
    static QString lookupKey(const QString &state, int tokens, const QString &bucket);

    bool loaded_ = false;
    QStringList positions_;
    QStringList factions_;
    QHash<int, QString> strokeText_;
    QHash<QString, QStringList> bucketHeroes_;
    QHash<QString, Decision> decisions_;
    QHash<QString, bool> targetStates_;
    int targetCount_ = 0;
    int policyStateCount_ = 0;
    double expectedWheelsPerActualSuccess_ = 0;
    QJsonObject metadata_;
};

QString decisionTypeName(DecisionType type);

} // namespace history

#endif // HISTORY_AUTO_STRATEGY_H
