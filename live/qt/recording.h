#pragma once
#include "timeline.h"
#include <thread>
namespace live {
class Recording {
    Timeline &timeline;
    QString path;
    int scale, fps;
    /* Output canvas: 400x480 per scale unit, or 400x240 for the Old 3DS
     * single-panel stream. */
    QSize canvas;
    bool allowReplace;
    std::thread worker;
    std::atomic<qint64> stopTime{0}, startTime{0};
    mutable std::mutex mutex;
    QString state = "starting", error;
    void run();

  public:
    Recording(Timeline &timeline, QString path, int scale, int fps, bool allowReplace = false,
              bool singlePanel = false);
    ~Recording();
    void stop();
    QJsonObject stats() const;
};
} // namespace live
