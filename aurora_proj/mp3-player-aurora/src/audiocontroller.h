#pragma once

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QTimer>
#include <QDateTime>
#include <qmqtt.h>

class AudioController : public QObject
{
    Q_OBJECT

    // Q_PROPERTY для связывания с QML
    Q_PROPERTY(QString currentTrackTitle READ currentTrackTitle NOTIFY stateChanged)
    Q_PROPERTY(QString currentArtist READ currentArtist NOTIFY stateChanged)
    Q_PROPERTY(int currentTrackId READ currentTrackId NOTIFY stateChanged)
    Q_PROPERTY(int positionSec READ positionSec WRITE seek NOTIFY positionChanged)
    Q_PROPERTY(int durationSec READ durationSec NOTIFY stateChanged)
    Q_PROPERTY(bool isPlaying READ isPlaying NOTIFY stateChanged)
    Q_PROPERTY(int volume READ volume WRITE setVolume NOTIFY volumeChanged)
    Q_PROPERTY(bool isConnected READ isConnected NOTIFY connectionChanged)
    Q_PROPERTY(QVariantList queueList READ queueList NOTIFY queueChanged)
    Q_PROPERTY(QVariantList trackList READ trackList NOTIFY trackListChanged)

public:
    explicit AudioController(QObject *parent = nullptr);

    QString currentTrackTitle() const { return m_currentTitle; }
    QString currentArtist() const { return m_currentArtist; }
    int currentTrackId() const { return m_currentTrackId; }
    int positionSec() const { return m_displayPositionSec; }
    int durationSec() const { return m_durationSec; }
    bool isPlaying() const { return m_isPlaying; }
    int volume() const { return m_volume; }
    bool isConnected() const { return m_client && m_client->isConnectedToHost(); }
    QVariantList queueList() const { return m_queue; }
    QVariantList trackList() const { return m_trackList; }

public slots:
    // Методы управления из QML
    Q_INVOKABLE void connectToBroker(const QString &host, 
                                     int port = 8883,
                                     const QString &username = QString(),
                                     const QString &password = QString(),
                                     bool useSsl = false);
    Q_INVOKABLE void disconnectFromBroker();
    Q_INVOKABLE void play();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void togglePlayPause();
    Q_INVOKABLE void seek(int seconds);
    Q_INVOKABLE void nextTrack();
    Q_INVOKABLE void prevTrack();
    Q_INVOKABLE void selectTrack(int trackIndex, const QString &title, const QString &artist, int durationSec);
    Q_INVOKABLE void selectTrack(const QString &title, const QString &artist, int durationSec);
    Q_INVOKABLE void setVolume(int volume);
    Q_INVOKABLE void requestSync();
    Q_INVOKABLE void addToQueue(const QString &trackId, const QString &title, int duration);
    Q_INVOKABLE void removeFromQueue(int index);
    Q_INVOKABLE void moveQueueItem(int fromIndex, int toIndex);

signals:
    void stateChanged();
    void positionChanged();
    void volumeChanged();
    void connectionChanged();
    void queueChanged();
    void trackListChanged();
    void trackListReceived(const QVariantList &tracks);
    void statusReceived(const QString &status, const QString &title, const QString &artist, int volume);
    void errorOccurred(const QString &message);

private slots:
    void onMqttConnected();
    void onMqttDisconnected();
    void onMqttReceived(const QMQTT::Message &message);
    void onInterpolationTick();

private:
    void sendMqttCommand(const QString &cmd, const QVariantMap &params = QVariantMap());

    QMQTT::Client *m_client;
    QTimer *m_interpolationTimer;

    // Состояние плеера
    int m_currentTrackId;
    QString m_currentTitle;
    QString m_currentArtist;
    int m_basePositionSec;
    int m_displayPositionSec;
    int m_durationSec;
    bool m_isPlaying;
    int m_volume;
    qint64 m_lastSyncTimestamp;
    QVariantList m_queue;
    QVariantList m_trackList;
};
