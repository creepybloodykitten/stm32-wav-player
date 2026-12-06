#include "audiocontroller.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QHostAddress>
#include <QTextCodec>
#include <QDebug>
#ifndef QT_NO_SSL
#include <QSslConfiguration>
#include <QSslError>
#endif

AudioController::AudioController(QObject *parent)
    : QObject(parent)
    , m_client(nullptr)
    , m_interpolationTimer(new QTimer(this))
    , m_currentTrackId(0)
    , m_currentTitle("track1")
    , m_currentArtist("unknown")
    , m_basePositionSec(0)
    , m_displayPositionSec(0)
    , m_durationSec(340)
    , m_isPlaying(false)
    , m_volume(50)
    , m_lastSyncTimestamp(0)
{
    // Локальный таймер для плавного хода секунд в UI (раз в 500 мс)
    m_interpolationTimer->setInterval(500);
    connect(m_interpolationTimer, &QTimer::timeout, this, &AudioController::onInterpolationTick);
}

void AudioController::connectToBroker(const QString &host, 
                                     int port,
                                     const QString &username,
                                     const QString &password,
                                     bool useSsl)
{
    qDebug() << "[MQTT] Подключение к брокеру:" << host << ":" << port << "SSL:" << useSsl;

    if (m_client) {
        if (m_client->isConnectedToHost()) {
            m_client->disconnectFromHost();
        }
        delete m_client;
        m_client = nullptr;
    }

#ifndef QT_NO_SSL
    if (useSsl || port == 8883) {
        QSslConfiguration sslConfig = QSslConfiguration::defaultConfiguration();
        sslConfig.setPeerVerifyMode(QSslSocket::VerifyNone);
        m_client = new QMQTT::Client(host, static_cast<quint16>(port), sslConfig, true, this);
    } else {
        m_client = new QMQTT::Client(QHostAddress(host), static_cast<quint16>(port), this);
    }
#else
    m_client = new QMQTT::Client(QHostAddress(host), static_cast<quint16>(port), this);
#endif

    m_client->setHostName(host);
    m_client->setPort(static_cast<quint16>(port));
    m_client->setVersion(QMQTT::V3_1_1);
    m_client->setCleanSession(true);

    if (!username.isEmpty()) {
        m_client->setUsername(username);
    }
    if (!password.isEmpty()) {
        m_client->setPassword(password.toUtf8());
    }

    QString clientId = "Aurora_Tablet_" + QString::number(QDateTime::currentMSecsSinceEpoch() % 100000);
    m_client->setClientId(clientId);

    connect(m_client, &QMQTT::Client::connected, this, &AudioController::onMqttConnected);
    connect(m_client, &QMQTT::Client::disconnected, this, &AudioController::onMqttDisconnected);
    connect(m_client, &QMQTT::Client::received, this, &AudioController::onMqttReceived);

#ifndef QT_NO_SSL
    connect(m_client, &QMQTT::Client::sslErrors, this, [this](const QList<QSslError> &) {
        qDebug() << "[MQTT] Игнорируем SSL предупреждения сертификата";
        if (m_client) m_client->ignoreSslErrors();
    });
#endif

    connect(m_client, &QMQTT::Client::error, this, [this](const QMQTT::ClientError error) {
        qWarning() << "[MQTT] Ошибка клиента:" << error;
        emit errorOccurred(QString("MQTT Error: %1").arg(static_cast<int>(error)));
    });

    m_client->connectToHost();
}

void AudioController::disconnectFromBroker()
{
    if (m_client && m_client->isConnectedToHost()) {
        qDebug() << "[MQTT] Отключение от брокера";
        m_client->disconnectFromHost();
    }
}

void AudioController::onMqttConnected()
{
    qDebug() << "[MQTT] Успешно подключено к EMQX брокеру!";
    emit connectionChanged();

    // Подписка на топики статуса от STM32 / ESP32 (QoS 0)
    m_client->subscribe("stm32/player/status", 0);
    m_client->subscribe("stm32/player/heartbeat", 0);
    m_client->subscribe("stm32/player/tracklist", 0);

    // Сразу запрашиваем актуальный треклист и статус
    requestSync();
}

void AudioController::onMqttDisconnected()
{
    qWarning() << "[MQTT] Отключено от брокера";
    emit connectionChanged();
}

void AudioController::onMqttReceived(const QMQTT::Message &message)
{
    QString topicName = message.topic();
    QByteArray payload = message.payload();

    qDebug() << "[MQTT IN] Топик:" << topicName << "байт:" << payload.size();

    QJsonParseError err;
    QJsonDocument doc = QJsonDocument::fromJson(payload, &err);
    if (err.error != QJsonParseError::NoError) {
        // Если ошибка парсинга (например, "invalid UTF8 string" из-за CP850/CP1251 символов в именах файлов SD),
        // пробуем восстановить строку через кодек CP850 или Latin1
        qWarning() << "[MQTT JSON] Предупреждение:" << err.errorString() << "- попытка восстановления через CP850/Latin1";

        QTextCodec *codec = QTextCodec::codecForName("IBM 850");
        if (!codec) codec = QTextCodec::codecForName("CP850");

        QString fixedText;
        if (codec) {
            fixedText = codec->toUnicode(payload);
        } else {
            fixedText = QString::fromLatin1(payload);
        }

        doc = QJsonDocument::fromJson(fixedText.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError) {
            qDebug() << "[MQTT JSON] JSON успешно восстановлен в валидный UTF-8!";
        } else {
            qWarning() << "[MQTT JSON ERROR] Ошибка парсинга после восстановления:" << err.errorString() << "Payload:" << payload;
            return;
        }
    }

    if (!doc.isObject() && !doc.isArray()) {
        qWarning() << "[MQTT JSON ERROR] JSON не является объектом или массивом:" << payload;
        return;
    }

    QJsonObject obj = doc.isObject() ? doc.object() : QJsonObject();

    if (topicName == "stm32/player/status") {
        QString statusStr = obj["status"].toString().toLower();
        m_isPlaying = (statusStr == "playing");

        if (obj.contains("track_id")) m_currentTrackId = obj["track_id"].toInt();
        if (obj.contains("position_sec")) {
            m_basePositionSec = obj["position_sec"].toInt();
            m_displayPositionSec = m_basePositionSec;
        }
        if (obj.contains("duration_sec")) m_durationSec = obj["duration_sec"].toInt();
        if (obj.contains("title") && !obj["title"].toString().trimmed().isEmpty()) {
            m_currentTitle = obj["title"].toString();
        }
        if (obj.contains("artist") && !obj["artist"].toString().trimmed().isEmpty()) {
            m_currentArtist = obj["artist"].toString();
        }

        if (obj.contains("volume")) {
            int newVol = obj["volume"].toInt();
            if (newVol != m_volume) {
                m_volume = newVol;
                emit volumeChanged();
            }
        }

        m_lastSyncTimestamp = QDateTime::currentMSecsSinceEpoch();

        if (m_isPlaying) {
            m_interpolationTimer->start();
        } else {
            m_interpolationTimer->stop();
        }

        qDebug().noquote() << QString("[STM32] Статус: %1 | Трек: %2 (%3) | %4/%5с | Громкость: %6%")
                                  .arg(statusStr, m_currentTitle, m_currentArtist)
                                  .arg(m_basePositionSec).arg(m_durationSec).arg(m_volume);

        emit stateChanged();
        emit positionChanged();
        emit statusReceived(statusStr, m_currentTitle, m_currentArtist, m_volume);
    }
    else if (topicName == "stm32/player/heartbeat") {
        int reportedSec = obj["pos_sec"].toInt();
        if (qAbs(reportedSec - m_displayPositionSec) > 1) {
            m_basePositionSec = reportedSec;
            m_displayPositionSec = reportedSec;
            m_lastSyncTimestamp = QDateTime::currentMSecsSinceEpoch();
            qDebug() << "[STM32] Heartbeat корректировка позиции:" << reportedSec << "с";
            emit positionChanged();
        }
    }
    else if (topicName == "stm32/player/tracklist") {
        qDebug() << "[MQTT] Принят топик tracklist! Длина payload:" << payload.size() << "байт";

        QJsonArray arr;
        if (doc.isObject()) {
            QJsonObject rootObj = doc.object();
            if (rootObj.contains("tracks") && rootObj["tracks"].isArray()) {
                arr = rootObj["tracks"].toArray();
            }
        } else if (doc.isArray()) {
            arr = doc.array();
        }

        m_trackList.clear();
        for (const QJsonValue &val : arr) {
            if (val.isObject()) {
                m_trackList.append(val.toObject().toVariantMap());
            }
        }
        qDebug() << "[MQTT] Треклист распарсен в AudioController. Количество треков:" << m_trackList.size();

        emit trackListChanged();
        emit trackListReceived(m_trackList);
    }
}

void AudioController::onInterpolationTick()
{
    if (!m_isPlaying) return;

    qint64 now = QDateTime::currentMSecsSinceEpoch();
    qint64 elapsedSec = (now - m_lastSyncTimestamp) / 1000;
    int calculated = m_basePositionSec + elapsedSec;

    if (calculated >= m_durationSec && m_durationSec > 0) {
        calculated = m_durationSec;
        m_isPlaying = false;
        m_interpolationTimer->stop();
        emit stateChanged();
    }

    if (calculated != m_displayPositionSec) {
        m_displayPositionSec = calculated;
        emit positionChanged();
    }
}

void AudioController::play()
{
    m_isPlaying = true;
    m_lastSyncTimestamp = QDateTime::currentMSecsSinceEpoch();
    m_interpolationTimer->start();
    emit stateChanged();

    sendMqttCommand("resume");
}

void AudioController::pause()
{
    m_isPlaying = false;
    m_interpolationTimer->stop();
    emit stateChanged();

    sendMqttCommand("pause");
}

void AudioController::togglePlayPause()
{
    if (m_isPlaying) {
        pause();
    } else {
        play();
    }
}

void AudioController::seek(int seconds)
{
    m_basePositionSec = seconds;
    m_displayPositionSec = seconds;
    m_lastSyncTimestamp = QDateTime::currentMSecsSinceEpoch();
    emit positionChanged();

    QVariantMap params;
    params["position_sec"] = seconds;
    sendMqttCommand("seek", params);
}

void AudioController::selectTrack(int trackIndex, const QString &title, const QString &artist, int durationSec)
{
    m_currentTrackId = trackIndex;
    m_currentTitle = title;
    m_currentArtist = artist;
    m_durationSec = durationSec;
    m_basePositionSec = 0;
    m_displayPositionSec = 0;
    m_isPlaying = true;
    m_lastSyncTimestamp = QDateTime::currentMSecsSinceEpoch();
    m_interpolationTimer->start();

    emit stateChanged();
    emit positionChanged();

    QVariantMap params;
    params["track"] = trackIndex;
    params["title"] = title;
    sendMqttCommand("play", params);
}

void AudioController::selectTrack(const QString &title, const QString &artist, int durationSec)
{
    selectTrack(0, title, artist, durationSec);
}

void AudioController::nextTrack()
{
    sendMqttCommand("next");
}

void AudioController::prevTrack()
{
    sendMqttCommand("prev");
}

void AudioController::setVolume(int volume)
{
    m_volume = qBound(0, volume, 100);
    emit volumeChanged();

    QVariantMap params;
    params["volume"] = m_volume;
    sendMqttCommand("set_volume", params);
}

void AudioController::requestSync()
{
    qDebug() << "[AudioController] Запрос синхронизации: отправка get_list, затем get_status";
    sendMqttCommand("get_list");
    QTimer::singleShot(250, this, [this]() {
        sendMqttCommand("get_status");
    });
}

void AudioController::addToQueue(const QString &trackId, const QString &title, int duration)
{
    QVariantMap item;
    item["trackId"] = trackId;
    item["title"] = title;
    item["duration"] = duration;
    m_queue.append(item);
    emit queueChanged();

    sendMqttCommand("queue_add", item);
}

void AudioController::removeFromQueue(int index)
{
    if (index >= 0 && index < m_queue.size()) {
        m_queue.removeAt(index);
        emit queueChanged();
        QVariantMap p;
        p["index"] = index;
        sendMqttCommand("queue_remove", p);
    }
}

void AudioController::moveQueueItem(int fromIndex, int toIndex)
{
    if (fromIndex >= 0 && toIndex >= 0 && fromIndex < m_queue.size() && toIndex < m_queue.size()) {
        m_queue.move(fromIndex, toIndex);
        emit queueChanged();
        QVariantMap p;
        p["from"] = fromIndex;
        p["to"] = toIndex;
        sendMqttCommand("queue_reorder", p);
    }
}

void AudioController::sendMqttCommand(const QString &cmd, const QVariantMap &params)
{
    if (!isConnected()) {
        qWarning() << "[COMMAND] MQTT не подключен, команда пропущена:" << cmd;
        return;
    }

    QJsonObject obj;
    obj["cmd"] = cmd;
    obj["client"] = "Aurora_Tablet";
    obj["timestamp"] = QDateTime::currentMSecsSinceEpoch();

    for (auto it = params.constBegin(); it != params.constEnd(); ++it) {
        obj[it.key()] = QJsonValue::fromVariant(it.value());
    }

    const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    QMQTT::Message msg;
    msg.setTopic("stm32/player/cmd");
    msg.setPayload(payload);
    msg.setQos(1);

    qDebug().noquote() << "[COMMAND]" << cmd << payload;
    m_client->publish(msg);
}
