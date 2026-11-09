#include <auroraapp.h>
#include <QtQuick>
#include <QQmlContext>
#include "audiocontroller.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.h.example"
#endif

int main(int argc, char *argv[])
{
    QScopedPointer<QGuiApplication> application(Aurora::Application::application(argc, argv));
    application->setOrganizationName(QStringLiteral("ru.auroraos"));
    application->setApplicationName(QStringLiteral("AudioHub"));

    QScopedPointer<QQuickView> view(Aurora::Application::createView());

    AudioController audioController;
    // Подключение к облачному MQTT брокеру EMQX Cloud по данным из secrets.h
    audioController.connectToBroker(
        QStringLiteral(SECRET_MQTT_BROKER),
        SECRET_MQTT_PORT,
        QStringLiteral(SECRET_MQTT_USER),
        QStringLiteral(SECRET_MQTT_PASS),
        SECRET_MQTT_USE_SSL
    );

    view->rootContext()->setContextProperty("audioController", &audioController);

    // Загружаем корневой файл приложения Авроры
    view->setSource(Aurora::Application::pathTo(QStringLiteral("qml/mp3_player_aurora.qml")));
    view->show();

    return application->exec();
}
