/*  Copyright 2021 - 2021, Andreas Oetken and the smartmetertomqtt contributors.

    This file is part of SmartMeterToMqtt.

    SmartMeterToMqtt is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    SmartMeterToMqtt is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with SmartMeterToMqtt.  If not, see <http://www.gnu.org/licenses/>.
 */
#include "SmartMeterToMqtt.hpp"
#include "MessageSourceSml.hpp"
#include "MessageSourceMbusSerial.hpp"
#include <QDebug>
#include <QRegularExpression>
#include <IMessageFilter.hpp>
#include <MessageFilterMean.hpp>
#include <MessageFilterSkip.hpp>
#include <MessageFilterDelta.hpp>
#include <MessageFilterIgnore.hpp>

SmartMeterToMqtt::SmartMeterToMqtt() : m_settings(this) {
}

SmartMeterToMqtt::SmartMeterToMqtt(const QString &settingsFileName) : m_settings(this), m_filename(settingsFileName) {
}

bool SmartMeterToMqtt::setup() {
    m_timer.setInterval(1000);
    connect(&m_timer, &QTimer::timeout, this, &SmartMeterToMqtt::timerTimedout);
    m_timer.start();
    if(!m_settings.open(m_filename))
    {
        qCritical() << "Failed to open settings.";
        return false;
    }
    const QJsonObject mqtt = m_settings["MQTT"].toObject();
    auto hostname = mqtt[QLatin1String("hostname")];
    if(hostname.isNull())
    {
        qCritical() << "Hostname must be supplied!";
        return false;
    }
    auto port = mqtt[QLatin1String("port")];
    if(port.isNull())
    {
        qCritical() << "Port must be supplied!";
        return false;
    }
    auto user = mqtt[QLatin1String("user")];
    if(user.isNull())
    {
        qCritical() << "User must be supplied!";
        return false;
    }
    auto password = mqtt[QLatin1String("password")];
    if(password.isNull())
    {
        qCritical() << "Password must be supplied!";
        return false;
    }
    auto clientid = mqtt[QLatin1String("clientId")];
    if(clientid.isNull())
    {
        qCritical() << "ClientId must be supplied!";
        return false;
    }
    uint32_t keepAliveSec = 60;
    auto keepAliveVal = mqtt[QLatin1String("keepAliveSec")];
    if(!keepAliveVal.isNull() && !keepAliveVal.isUndefined() && keepAliveVal.toInt() >= 10)
        keepAliveSec = static_cast<uint32_t>(keepAliveVal.toInt());
    if(!setupClient(
            hostname.toString(),
            port.toInt(),
            user.toString(),
            password.toString(),
            clientid.toString(),
            keepAliveSec
    )){
        qCritical() << "Failed to setup MQTT client!";
        return false;
    }
    auto haDiscoveryPrefix = mqtt[QLatin1String("haDiscoveryPrefix")];
    if(!haDiscoveryPrefix.isNull())
        m_haDiscoveryPrefix = haDiscoveryPrefix.toString();

    if(!getMessageSources())
    {
        qCritical() << "Failed to setup MessageSources!";
        return false;
    }
    return true;
}

bool SmartMeterToMqtt::getMessageSources()
{
    auto messageSources = m_settings["MessageSources"].toArray();
    foreach (const auto & messageSourceVal, messageSources) {
        const QJsonObject messageSource = messageSourceVal.toObject();
        int32_t rc = -1;
        IMessageSource * iMessageSource = nullptr;
        auto type = messageSource[QLatin1String("type")];
        auto topic = messageSource[QLatin1String("topic")];
        auto device = messageSource[QLatin1String("device")];
        auto baudrate = messageSource[QLatin1String("baudrate")];
        if(type.isNull() || topic.isNull() || device.isNull() || baudrate.isNull())
        {
            qCritical() << "Settings: Message source is corrupt!";
            return false;
        }
        auto deviceName = messageSource[QLatin1String("deviceName")];
        auto deviceId   = messageSource[QLatin1String("deviceId")];
        auto obisTopics = messageSource[QLatin1String("obisTopics")].toBool(false);

        if(type.toString() == "MbusSerial")
        {
            auto addressesString = messageSource[QLatin1String("addresses")];
            if(addressesString.isNull())
            {
                qCritical() << "Settings: Message source is corrupt!";
                return false;
            }
            auto pollIntervalSec = messageSource[QLatin1String("pollIntervalSec")];
            if(pollIntervalSec.isNull())
            {
                qCritical() << "Settings: Message source is corrupt!";
                return false;
            }
            QStringList addresses;
            for (auto & address : addressesString.toString().trimmed().split(','))
            {
                addresses.append(address.trimmed());
            }
            auto ms = new MessageSourceMbusSerial(topic.toString(), device.toString(), addresses, baudrate.toInt(), pollIntervalSec.toInt(),
                                                  deviceName.toString(), deviceId.toString());
            rc = ms->setup();
            addMessageSource(ms);
            iMessageSource = ms;
        }
        else if(type == "Sml")
        {
            auto ms = new MessageSourceSml(topic.toString(), device.toString(), baudrate.toInt(),
                                           deviceName.toString(), deviceId.toString(),
                                           obisTopics);
            rc = ms->setup();
            addMessageSource(ms);
            iMessageSource = ms;
        }
        else
        {
            qCritical() << "Settings: unknown message source" << type;
            return false;
        }
        if (rc){
            qCritical() << "Settings: setting up message source" << type << "FAILED with" << rc;
            return false;
        }
        auto messageFilters = messageSource[QLatin1String("MessageFilters")].toArray();
        if(!getFilters(messageFilters, iMessageSource))
        {
            return false;
        }
    }
    if(messageSources.isEmpty())
    {
        qCritical() << "Settings: No message sources defined!";
        return false;
    }
    return true;
}

bool SmartMeterToMqtt::getFilters(QJsonArray & messageFilters, IMessageSource *messageSource) {
    foreach (const auto &messageFilterVal, messageFilters) {
        const QJsonObject messageFilter = messageFilterVal.toObject();
            auto type = messageFilter[QLatin1String("type")];
        if (type.isNull()) {
            qCritical() << "Settings: Message Filter is corrupt!";
            return false;
        }
        auto datapoint = messageFilter[QLatin1String("datapoint")];
        if (datapoint.isNull()) {
            qCritical() << "Settings: Message Filter is corrupt!";
            return false;
        }
        qDebug() << type << datapoint;
        if (type.toString().compare("Mean", Qt::CaseInsensitive) == 0) {
            auto windowSize = messageFilter[QLatin1String("windowSize")];
            if (windowSize.isNull()) {
                qCritical() << "Settings: Message Filter is corrupt!";
                return false;
            }
            auto threshold = messageFilter[QLatin1String("threshold")];
            double threasholdValue = std::nan("");
            if(!threshold.isNull() && !threshold.isUndefined())
                threasholdValue = threshold.toDouble();
            auto postThresholdIncreaseSampleCount = messageFilter[QLatin1String("postThresholdIncreaseSampleCount")];
            uint32_t postThresholdIncreaseSampleCountValue = 0;
            if(!postThresholdIncreaseSampleCount.isNull() && !postThresholdIncreaseSampleCount.isUndefined())
                postThresholdIncreaseSampleCountValue = postThresholdIncreaseSampleCount.toInt();
            auto rename = messageFilter[QLatin1String("rename")];
            auto filter = new MessageFilterMean(windowSize.toInt(), threasholdValue,
                                                postThresholdIncreaseSampleCountValue, rename.toString());
            messageSource->addFilter(datapoint.toString(), filter);

        } else if (type.toString().compare("Skip", Qt::CaseInsensitive) == 0) {
            auto skipCount = messageFilter[QLatin1String("skipCount")];
            auto rename = messageFilter[QLatin1String("rename")];
            qDebug() << skipCount << rename;
            if (skipCount.isNull()) {
                qCritical() << "Settings: Message Filter is corrupt!";
                return false;
            }
            auto filter = new MessageFilterSkip(skipCount.toInt(), rename.toString());
            messageSource->addFilter(datapoint.toString(), filter);
        }else if (type.toString().compare("Delta", Qt::CaseInsensitive) == 0) {
            auto rename = messageFilter[QLatin1String("rename")];
            qDebug() << rename;
            auto filter = new MessageFilterDelta(rename.toString());
            messageSource->addFilter(datapoint.toString(), filter);
        } else if (type.toString().compare("Ignore", Qt::CaseInsensitive) == 0) {
            auto filter = new MessageFilterIgnore();
            messageSource->addFilter(datapoint.toString(), filter);
        } else {
            qCritical() << "Settings: Unknown Message Filter type:" << type.toString();
            return false;
        }

    }
    return true;
}

bool SmartMeterToMqtt::setupClient(QString hostname, uint16_t port, QString user, QString password, QString clientId, uint32_t keepAliveTime) {
    // Setup MQTT client
    m_client = new QMqttClient(this);
    m_client->setHostname(hostname);
    m_client->setPort(port);
    m_client->setUsername(user);
    m_client->setPassword(password);
    m_client->setKeepAlive(keepAliveTime);
    m_client->setClientId(clientId);
    // Setup keep alive
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    m_client->setAutoKeepAlive(true);
#else
    m_keepAliveSendTimer.setInterval(keepAliveTime * 1000);
    connect(&m_keepAliveSendTimer, &QTimer::timeout, [this](){
        // Manual ping request if old version of QtMQTT
        if(m_client->state() == QMqttClient::Connected)
            m_client->requestPing();
    });
    m_keepAliveSendTimer.start();
#endif

    // Backoff reconnect timer (never call connectToHost() synchronously from disconnected)
    m_reconnectTimer.setSingleShot(true);
    connect(&m_reconnectTimer, &QTimer::timeout, this, &SmartMeterToMqtt::attemptReconnect);

    // Keep alive watchdog: if no PINGRESP arrives within 2*keepAlive + 15s (or the
    // client is stuck in Connecting on a half-open TCP socket), abort via
    // disconnectFromHost() so connectToHost() is not silently ignored as a no-op.
    m_keepAliveTimer.setInterval(static_cast<int>((keepAliveTime * 2 + 15) * 1000));
    connect(&m_keepAliveTimer, &QTimer::timeout, this, [this](){
        qWarning() << "MQTT keepalive timeout (state=" << m_client->state()
                   << ", error=" << m_client->error() << ") - forcing reconnect";
        if (m_client->state() != QMqttClient::Disconnected) {
            m_client->disconnectFromHost();
        }
        scheduleReconnect();
    });
    connect(m_client, &QMqttClient::stateChanged, this, &SmartMeterToMqtt::updateLogStateChange);
    connect(m_client, &QMqttClient::disconnected, this, &SmartMeterToMqtt::brokerDisconnected);
    connect(m_client, &QMqttClient::errorChanged, this, &SmartMeterToMqtt::brokerErrorChanged);
    connect(m_client, &QMqttClient::pingResponseReceived, this, [this]() {
        const QString content = QDateTime::currentDateTime().toString()
                                + QLatin1String(" PingResponse")
                                + QLatin1Char('\n');
        qDebug() << content;
        // Restart keep alive watchdog
        m_keepAliveTimer.start();
    });
    // Not used but we can just print it in case anyone wants to test stuff
    // Might be used to setup refresh rate, etc.
    connect(m_client, &QMqttClient::messageReceived, this, [this](const QByteArray &message, const QMqttTopicName &topic) {
        const QString content = QDateTime::currentDateTime().toString()
                                + QLatin1String(" Received Topic: ")
                                + topic.name()
                                + QLatin1String(" Message: ")
                                + message
                                + QLatin1Char('\n');
        qDebug() << content;
    });

    // connect to host
    m_client->connectToHost();
    m_keepAliveTimer.start();
    return true;
}


bool SmartMeterToMqtt::publishMqttMessage(QString topic, QVariant message, bool retain) {
    if (!m_client || m_client->state() != QMqttClient::Connected) {
        return false;
    }
    QString messageString = QString();
    if (message.typeId() == QMetaType::Double){
        messageString = QString("%1").arg(message.value<double>(), 0, 'g', 12);
    } else {
        messageString = message.toString();
    }
    qDebug() << "Sending" << topic << messageString;
    return (m_client->publish(topic, messageString.toUtf8(), 0, retain) != -1);
}

void SmartMeterToMqtt::updateLogStateChange(QMqttClient::ClientState state) {
    if(state == QMqttClient::ClientState::Disconnected) {
        qWarning() << "MQTT Disconnected!";
    } else if(state == QMqttClient::ClientState::Connecting) {
        qDebug() << "MQTT Connecting!";
    } else if(state == QMqttClient::ClientState::Connected) {
        qInfo() << "MQTT Connected to" << m_client->hostname() << ":" << m_client->port();
        m_reconnectDelayMs = 5000;
        m_reconnectTimer.stop();
        m_keepAliveTimer.start();
    }
}

void SmartMeterToMqtt::scheduleReconnect() {
    if (!m_client || m_client->state() == QMqttClient::Connected) {
        return;
    }
    if (m_reconnectTimer.isActive()) {
        return;
    }
    qWarning() << "Scheduling MQTT reconnect in" << (m_reconnectDelayMs / 1000) << "s";
    m_reconnectTimer.start(m_reconnectDelayMs);
    m_reconnectDelayMs = qMin(m_reconnectDelayMs * 2, 30000);
}

void SmartMeterToMqtt::attemptReconnect() {
    if (!m_client || m_client->state() == QMqttClient::Connected) {
        return;
    }
    if (m_client->state() != QMqttClient::Disconnected) {
        // Abort stuck Connecting socket and retry shortly once it transitions to Disconnected
        qWarning() << "MQTT still in state" << m_client->state() << "- aborting before reconnect";
        m_client->disconnectFromHost();
        m_reconnectTimer.start(2000);
        return;
    }
    qInfo() << "Attempting MQTT reconnect to" << m_client->hostname() << ":" << m_client->port();
    m_client->connectToHost();
    m_keepAliveTimer.start();
}

void SmartMeterToMqtt::brokerDisconnected() {
    qWarning() << "MQTT broker disconnected (error=" << m_client->error() << ")";
    scheduleReconnect();
}

void SmartMeterToMqtt::brokerErrorChanged(QMqttClient::ClientError error) {
    if (error == QMqttClient::NoError) {
        return;
    }
    qWarning() << "MQTT client error:" << error;
    if (m_client->state() != QMqttClient::Disconnected) {
        m_client->disconnectFromHost();
    }
    scheduleReconnect();
}

void SmartMeterToMqtt::timerTimedout() {
    static uint32_t x = 0;
    publishMqttMessage("test/test", x++, false);
}

bool SmartMeterToMqtt::addMessageSource(IMessageSource *messageSource) {
    connect(messageSource, &IMessageSource::messageReceived, this, &SmartMeterToMqtt::messageReceived);
    connect(messageSource, &IMessageSource::entityDiscovered, this, &SmartMeterToMqtt::entityDiscovered);
    return true;
}

void SmartMeterToMqtt::messageReceived(QString topic, QVariant message) {
    publishMqttMessage(topic, message, true);
}

void SmartMeterToMqtt::entityDiscovered(QString stateTopic, QString entityId, QString deviceId, QString deviceName, QString sourceType) {
    publishHaDiscovery(stateTopic, entityId, deviceId, deviceName, sourceType);
}

bool SmartMeterToMqtt::publishHaDiscovery(const QString &stateTopic, const QString &entityId,
                                           const QString &deviceId, const QString &deviceName,
                                           const QString &sourceType)
{
    // Build a unique_id by combining deviceId and entityId (sanitised)
    QString sanitizedEntity = entityId;
    sanitizedEntity.replace(QRegularExpression("[^a-zA-Z0-9_]"), "_");
    QString sanitizedDevice = deviceId;
    sanitizedDevice.replace(QRegularExpression("[^a-zA-Z0-9_]"), "_");

    QString uniqueId = sanitizedDevice + "_" + sanitizedEntity;

    // Discovery topic: homeassistant/sensor/<unique_id>/config
    QString discoveryTopic = m_haDiscoveryPrefix + "/sensor/" + uniqueId + "/config";

    // Device object – all entities for the same deviceId share this block
    QJsonObject device;
    device["identifiers"] = QJsonArray{ deviceId };
    device["name"]        = deviceName;
    device["model"]       = sourceType;
    device["manufacturer"] = "SmartMeterToMqtt";

    // Sensor config payload
    QJsonObject payload;
    payload["name"]        = entityId;
    payload["unique_id"]   = uniqueId;
    payload["state_topic"] = stateTopic;
    payload["device"]      = device;

    if (!m_client || m_client->state() != QMqttClient::Connected) {
        return false;
    }
    QByteArray payloadBytes = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    qDebug() << "Publishing HA discovery:" << discoveryTopic;
    return (m_client->publish(discoveryTopic, payloadBytes, 0, true) != -1);
}
