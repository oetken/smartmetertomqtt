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
#include "MessageSourceSml.hpp"
#include <QByteArrayMatcher>
#include "sml/sml_file.h"
#include <QTextStream>
#include <QDebug>
#include "ObisCode.hpp"
#include "UsbReset.hpp"

#if defined(Q_OS_LINUX)
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <libudev.h>
#endif

MessageSourceSml::MessageSourceSml(QString topicBase, QString device, uint32_t baudrate,
                                   QString deviceName, QString deviceId, bool obisTopics)
    : topicBase_(topicBase), device_(device), baudrate_(baudrate), connected_(false), dataWatchdog_(QTimer())
{
    m_obisTopics = obisTopics;
    m_sourceType = "Sml";
    m_deviceName = deviceName.isEmpty() ? topicBase : deviceName;
    m_deviceId   = deviceId.isEmpty()   ? topicBase : deviceId;
    usbReset_ = new UsbReset(device);
}

MessageSourceSml::~MessageSourceSml(void){
    delete usbReset_;
}

int32_t MessageSourceSml::setup() {
     // setup data watchdog to detect broken USB connection
    connect(&dataWatchdog_, &QTimer::timeout, this, &MessageSourceSml::handleWatchdog);
    dataWatchdog_.setInterval(dataWatchdogTimeMs_);

    // connect serial port
    bool success = connectUart();
    if(success) {
        connect(&serialPort_, &QSerialPort::readyRead, this, &MessageSourceSml::handleReadReady);
        return 0;
    }
   
    return 1;
}

bool MessageSourceSml::connectUart(bool retry)
{
    disconnectUart();

    serialPort_.setBaudRate(QSerialPort::BaudRate(baudrate_));
    serialPort_.setPortName(device_);
    if(!serialPort_.open(QIODevice::ReadOnly)) {
        qCritical() << "Failed to open serial port" << device_ << ":" << serialPort_.errorString();
        if (retry){
            resetUsbDevice();
            qCritical() << "Trying to reconnect after" << retryTimeMs_ << "ms";
            QTimer::singleShot(retryTimeMs_, this, &MessageSourceSml::retryConnectUart);
        }
        return false;
    }

    // start watchdog
    dataWatchdog_.start();
    connected_ = true;

    return true;
}

void MessageSourceSml::disconnectUart()
{
    if (connected_){
        serialPort_.close();
        connected_ = false;
    }
    dataWatchdog_.stop();
    serialPort_.clearError();
}

void MessageSourceSml::handleReadReady()
{
    qDebug() << "ReadReady";
    readData_.append(serialPort_.readAll());
    QByteArrayMatcher matcher(startPattern_, sizeof(startPattern_));
    auto index = matcher.indexIn(readData_);
    if(index >= 0)
    {
	qDebug() << "Found start pattern" << index;
        readData_.remove(0, index);
        QByteArrayMatcher matcher(endPattern_, sizeof(endPattern_));
        index = matcher.indexIn(readData_, sizeof(startPattern_));
        if(index >= 0)
        {
    	    qDebug() << "Found end pattern";
            sml_file *file = sml_file_parse((unsigned char*)(readData_.constData()) + sizeof(startPattern_), index - sizeof(startPattern_));
            if (!file) {
                readData_.remove(0, index + sizeof(endPattern_));
                return;
            }
            int i = 0;

            // data received, restart watchdog
            if (file->messages_len > 0){
                dataWatchdog_.start();
            }
            
            for (i = 0; i < file->messages_len; i++) {
                sml_message *message = file->messages ? file->messages[i] : nullptr;
                if (!message || !message->message_body || !message->message_body->tag || !message->message_body->data) {
                    continue;
                }
                if (*message->message_body->tag == SML_MESSAGE_GET_LIST_RESPONSE) {
                   sml_list *entry;
                   sml_get_list_response *body;
                   body = (sml_get_list_response *) message->message_body->data;
                   for (entry = body->val_list; entry != NULL; entry = entry->next) {
                      if (!entry->obj_name || !entry->obj_name->str || !entry->value) {
                          continue;
                      }
                      ObisCode obis = ObisCode(entry->obj_name);
                      QVariant value;
                      QString str = QString();
                      QTextStream vs(&str);
                      switch (entry->value->type) {
                         // Octet String (exact decoding depends on datapoint...)
                         case 0x00: 
                         {
                            if (!entry->value->data.bytes || !entry->value->data.bytes->str) {
                                break;
                            }
                            bool doASCII = true;
                            int j;
                            
                            // check if all values are valid printable characters
                            for (j = 0; j < entry->value->data.bytes->len; j++) {
                                if (!(entry->value->data.bytes->str[j] >= char('0') && entry->value->data.bytes->str[j] <= char('z'))){
                                    doASCII = false;
                                }
                            }

                            // convert array to string
                            for (j = 0; j < entry->value->data.bytes->len; j++) {
                                if (doASCII){
                                    str.append(QChar(entry->value->data.bytes->str[j]));
                                }else{
                                    str.append(QString::number(entry->value->data.bytes->str[j], 16).rightJustified(2, QLatin1Char('0')));
                                }
                            }
                            value.setValue(str);
                            break;
                         }

                         // Boolean
                         case 0x40: if (entry->value->data.boolean) value.setValue<bool>(*entry->value->data.boolean); break;

                         // Signed Integers
                         case 0x51: if (entry->value->data.int8)  value.setValue<double>(*entry->value->data.int8);  break;
                         case 0x52: if (entry->value->data.int16) value.setValue<double>(*entry->value->data.int16); break;
                         case 0x54: if (entry->value->data.int32) value.setValue<double>(*entry->value->data.int32); break;
                         case 0x58: if (entry->value->data.int64) value.setValue<double>(*entry->value->data.int64); break;

                         // Unsigned Integers
                         case 0x61: if (entry->value->data.uint8)  value.setValue<double>(*entry->value->data.uint8);  break;
                         case 0x62: if (entry->value->data.uint16) value.setValue<double>(*entry->value->data.uint16); break;
                         case 0x64: if (entry->value->data.uint32) value.setValue<double>(*entry->value->data.uint32); break;
                         case 0x68: if (entry->value->data.uint64) value.setValue<double>(*entry->value->data.uint64); break;

                         // Should never be reached
                         default:
                            vs << "Unkown type: " << Qt::hex << Qt::showbase << entry->value->type;
                            value.setValue(str);
                      }
                      if (value.isNull()) {
                          continue;
                      }
                      if (value.typeId() == QMetaType::Double){
                        double val = value.value<double>();
                        // 0.1.x behaviour: only the -1 marker is applied (1e-4); any other
                        // scaler (including 0, used e.g. for 1-0:16.7.0*255) is ignored.
                        // Multiplying by the raw scaler turned active power into 0 W.
                        int scaler = (entry->scaler) ? *entry->scaler : 1;
                        if (scaler == -1)
                            val *= 0.0001;
                        value.setValue(val);
                      }
                      QString name = obis.toString();
                      QString code = obis.toObisString();
                      // 0.1.x published raw OBIS codes as MQTT topics; keep that available
                      // for installations whose Home Assistant sensors rely on them.
                      if (m_obisTopics)
                          name = code;
                      if(m_filters.contains(name) || m_filters.contains(code))
                      {
                        auto filters = m_filters.values(code) + m_filters.values(name);
                        for(auto filter : filters)
                        {
                            QVariant variant = filter->filter(value);
                            QString string = filter->rename(name);
                            if(!variant.isNull())
                            {
                                if(variant.canConvert<QVariantList>())
                                {
                                    for(QVariant element : variant.toList())
                                    {
                                        QString fullTopic = topicBase_ + "/" + string;
                                        if(!m_discoveredEntities.contains(fullTopic)) {
                                            m_discoveredEntities.insert(fullTopic);
                                            emit entityDiscovered(fullTopic, string, m_deviceId, m_deviceName, m_sourceType);
                                        }
                                        emit messageReceived(fullTopic, element);
                                        qDebug() << "filtered" << string << element;
                                    }
                                } else {
                                    QString fullTopic = topicBase_ + "/" + string;
                                    if(!m_discoveredEntities.contains(fullTopic)) {
                                        m_discoveredEntities.insert(fullTopic);
                                        emit entityDiscovered(fullTopic, string, m_deviceId, m_deviceName, m_sourceType);
                                    }
                                    emit messageReceived(fullTopic, variant);
                                    qDebug() << "filtered" << string << variant;
                                }
                            }
                            // else {
                            //     emit messageReceived(topicBase_ + "/" + string, variant);
                            //     qDebug() << "filtered" << string << variant;
                            // }
                        }
                      } else {
                          QString fullTopic = topicBase_ + "/" + name;
                          if(!m_discoveredEntities.contains(fullTopic)) {
                              m_discoveredEntities.insert(fullTopic);
                              emit entityDiscovered(fullTopic, name, m_deviceId, m_deviceName, m_sourceType);
                          }
                          emit messageReceived(fullTopic, value);
                          qDebug() << name << value;
                      }
                   }
                }
            }
            sml_file_free(file);
            readData_.remove(0, index + sizeof(endPattern_));
        } else if (readData_.length() > 65536) {
            // Prevent unbounded growth if a start pattern is followed by garbage without an end pattern
            readData_.clear();
        }
    }
    else
    {
        if (readData_.length() > static_cast<qsizetype>(sizeof(startPattern_))) {
            readData_.remove(0, readData_.length() - static_cast<qsizetype>(sizeof(startPattern_)));
        }
    }
}

void MessageSourceSml::handleWatchdog()
{
    qCritical() << "DATA WATCHDOG TIMEDOUT";

    disconnectUart();
    resetUsbDevice();
    
    QTimer::singleShot(2000, this, &MessageSourceSml::retryConnectUart);
}

void MessageSourceSml::resetUsbDevice()
{
    usbReset_->doReset();
}
