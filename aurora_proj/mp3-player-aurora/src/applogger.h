#pragma once

#include <QString>

class AppLogger
{
public:
    static void init(const QString &logDir = QString());
    static void shutdown();

private:
    AppLogger() = delete;
};
