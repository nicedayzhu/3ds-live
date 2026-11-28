#include "imaging.h"
#include "model_check.h"
#include "native_detail.h"
#include <QtCore>
#include <QColor>
#include <QDebug>
extern "C" {
#include "live_codec.h"
#include "live_gray.h"
}
#include "live_tile_wire.h"
#include "live_gray_mid.h"
using namespace live;

static bool checkMidGray() {
    QByteArray raw(4 + LIVE_GRAY_MID_RAW_BYTES, char(0));
    raw.replace(0, 4, "LG4R");
    QImage reference(250, 150, QImage::Format_Grayscale8);
    for (int x = 0; x < 250; ++x) {
        for (int r = 0; r < 150; r += 2) {
            const int a = (x + 3 * r) & 15, b = (5 * x + r + 7) & 15;
            raw[4 + x * 75 + r / 2] = char(a | (b << 4));
            reference.scanLine(149 - r)[x] = uchar(a * 17);
            reference.scanLine(148 - r)[x] = uchar(b * 17);
        }
    }
    const auto expected = reference.scaled(400, 240, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                                   .convertToFormat(QImage::Format_RGB888);
    return decode(raw, 400) == expected && decode(raw, 320).isNull() && decode(raw.chopped(1), 400).isNull();
}

static bool checkGrayWire() {
    QByteArray wire(LIVE_GRAY_TOP_BYTES, '\0');
    wire.replace(0, 4, "LTG1");
    // The top-left and bottom-right source pixels occupy different LCD columns
    // and inverted rows. Each sampled pixel expands to a 2 x 2 display block.
    wire[91] = char(0xf0);
    wire[93] = char(0x10);
    wire[4414] = char(0xf0);
    wire[4415] = char(0x08);
    const auto image = decode(wire, 400);
    if (image.size() != QSize(400, 240) || image.format() != QImage::Format_RGB888 ||
        !decode(wire, 320).isNull() || !decode(wire.chopped(1), 400).isNull() ||
        !decode(wire + 'x', 400).isNull()) return false;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) {
            const bool white = (x < 2 && y < 2) || (x >= 398 && y >= 238);
            if (image.pixel(x, y) != (white ? qRgb(255,255,255) : qRgb(0,0,0))) return false;
        }
    auto grayPixel = [](QByteArray &payload, int height, int x, int y) {
        const int row = height - 1 - y;
        const int tile = 4 + ((x / 4) * (height / 4) + row / 4) * 3;
        const int bit = (row % 4) * 4 + x % 4;
        payload[tile] = char(0xf0);
        payload[tile + 1 + bit / 8] |= char(1u << (bit % 8));
    };
    // The north-west corner of a black sample touches two white neighbours.
    // Blend that one output pixel. The other three should still be black.
    grayPixel(wire, 120, 50, 49);
    grayPixel(wire, 120, 49, 50);
    const auto diagonal = decode(wire, 400);
    if (diagonal.pixel(100,100) != qRgb(128,128,128) ||
        diagonal.pixel(101,100) != qRgb(0,0,0) || diagonal.pixel(100,101) != qRgb(0,0,0) ||
        diagonal.pixel(101,101) != qRgb(0,0,0)) return false;

    QByteArray native(LIVE_GRAY_NATIVE_BYTES, 0);
    native.replace(0, 4, "LTG2");
    for (int y = 0; y < 240; ++y)
        for (int x = 0; x < 400; ++x)
            if ((x + y) % 2) grayPixel(native, 240, x, y);
    const auto full = decode(native, 400);
    if (full.size() != QSize(400,240) || !decode(native,320).isNull() ||
        !decode(native.chopped(1),400).isNull() || !decode(native + 'x',400).isNull()) return false;
    for (int y = 0; y < 240; ++y)
        for (int x = 0; x < 400; ++x)
            if (full.pixel(x,y) != ((x + y) % 2 ? qRgb(255,255,255) : qRgb(0,0,0))) return false;
    return true;
}

static bool checkTileWire() {
    QByteArray raw(LIVE_TOP_TILE_BYTES, Qt::Uninitialized);
    QByteArray packed(LIVE_TOP_TILE_BYTES, Qt::Uninitialized);
    std::array<quint16, 200 * 120> pixels{};
    LZ4_stream_t work;
    quint32 seed = 123;
    for (int pattern = 0; pattern < 3; ++pattern) {
        for (int x = 0; x < 200; ++x) for (int y = 0; y < 120; ++y) {
            seed = seed * 1664525 + 1013904223;
            pixels[x * 120 + y] = pattern == 0 ? 0 : pattern == 1 ?
                (x / 8 * 137 + y / 8 * 325) & 65535 : seed >> 16;
        }
        if (live_encode_top_tiles(pixels.data(), reinterpret_cast<uchar *>(raw.data()), raw.size()) !=
            LIVE_TOP_TILE_BYTES) return false;
        const auto n = live_tile_pack(&work, reinterpret_cast<const uchar *>(raw.data()), raw.size(),
                                      reinterpret_cast<uchar *>(packed.data()), packed.size());
        const auto original = decode(raw, 400);
        if (original.isNull()) return false;
        if (pattern == 2) {
            if (n) return false;
            continue;
        }
        if (!n || live_data_packets(quint32(n)) >= live_data_packets(raw.size())) return false;
        const auto wire = packed.left(n);
        if (decode(wire, 400) != original || !decode(wire, 320).isNull() ||
            !decode(wire.chopped(2), 400).isNull() ||
            !decode(wire + QByteArray(LIVE_TILE_PACK_LIMIT, '0'), 400).isNull()) return false;
    }
    return true;
}

static bool checkSampledJpeg() {
    for (int w : {400, 320}) {
        QImage small(w / 2, 120, QImage::Format_RGB888);
        small.fill(Qt::red);
        /* A 6x6 block survives 4:2:0 chroma subsampling; one pixel does not. */
        for (int y = 0; y < 6; ++y)
            for (int x = 0; x < 6; ++x)
                small.setPixelColor(x, y, Qt::blue);
        QByteArray jpeg;
        QBuffer buffer(&jpeg);
        if (!buffer.open(QIODevice::WriteOnly) || !small.save(&buffer, "JPEG", 95)) return false;
        /* The player doubles the panel through cubic plus a light unsharp
         * mask, so check the picture it produces rather than an exact bitmap:
         * geometry, the red field, the blue corner block, and that the result
         * is not a plain bilinear double. */
        const QImage doubled = decode(jpeg, w);
        if (doubled.size() != QSize(w, 240) || doubled.format() != QImage::Format_RGB888) return false;
        const QColor field = doubled.pixelColor(w / 2, 120);
        const QColor corner = doubled.pixelColor(3, 3);
        if (field.red() < 150 || field.blue() > 80) return false;
        if (corner.blue() <= field.blue() || corner.red() >= field.red()) return false;
        const QImage bilinear = QImage::fromData(jpeg, "JPEG")
                                    .scaled(w, 240, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                                    .convertToFormat(QImage::Format_RGB888);
        if (bilinear.isNull() || doubled == bilinear) return false;
        if (!decode(jpeg, w == 400 ? 320 : 400).isNull()) return false;
    }
    return true;
}

static bool checkLayout() {
    Images screens{QImage(400, 240, QImage::Format_RGB888), QImage(320, 240, QImage::Format_RGB888)};
    screens[0].fill(Qt::red);
    screens[1].fill(Qt::green);
    for (int scale : {1, 2}) {
        const auto canvas = compose(screens, scale);
        if (canvas.size() != QSize(400, 480) * scale ||
            canvas.pixelColor(0, 240 * scale - 1) != QColor(Qt::red) ||
            canvas.pixelColor(40 * scale - 1, 240 * scale) != QColor(Qt::black) ||
            canvas.pixelColor(40 * scale, 240 * scale) != QColor(Qt::green) ||
            canvas.pixelColor(360 * scale - 1, 480 * scale - 1) != QColor(Qt::green) ||
            canvas.pixelColor(360 * scale, 480 * scale - 1) != QColor(Qt::black))
            return false;
    }
    return true;
}

static bool checkJpegDetail() {
    QImage textEdges(320, 240, QImage::Format_RGB888);
    for (int y = 0; y < textEdges.height(); ++y) {
        auto *p = textEdges.scanLine(y);
        for (int x = 0; x < textEdges.width(); ++x) {
            const int values[] = {32, 35, 48, 215, 232, 233, 230, 215, 48, 35};
            p[3*x] = p[3*x+1] = p[3*x+2] = uchar(values[x % 10]);
        }
    }
    const auto normal = nativeDetail(textEdges);
    return normal != textEdges && nativeDetail(textEdges, 36) == normal &&
           nativeDetail(textEdges, 0) == normal && nativeDetail(textEdges, 14) == textEdges;
}

// Optional hardware check: test_picture --span-fallback <release models directory>.
static bool checkSpanFallback(const QDir &models) {
    QTemporaryDir work;
    if (!work.isValid() || !QFile::copy(models.filePath("span.onnx"), work.filePath("span.onnx"))) return false;
    const QString stats = work.filePath("screens.json");
    auto usesFp32 = [&] {
        if (checkModels(work.path(), stats, "span", {}) != 0) return false;
        QFile file(stats);
        if (!file.open(QIODevice::ReadOnly)) return false;
        const auto screens = QJsonDocument::fromJson(file.readAll()).object()["screens"].toArray();
        if (screens.size() != 2) return false;
        for (const auto &screen : screens) {
            const auto row = screen.toObject();
            if (row["backend"] != "DirectML FP32" || !row["backend_fallback"].toString().contains("DirectML FP16:") ||
                row["output_width"].toInt() != 2 * row["width"].toInt() || row["output_height"] != 480) return false;
        }
        return true;
    };
    // Exercise both a missing FP16 model and a valid ONNX graph whose input is incompatible at dispatch.
    return usesFp32() && QFile::copy(models.filePath("dncnn.onnx"), work.filePath("span-fp16.onnx")) && usesFp32();
}

// Optional image-quality measurements use the production receiver's codecs and model.
// Pass an input folder of <name>-400.jpg / <name>-320.jpg and a fresh output folder.
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    configureOpenCV();
    /* Name the failing check: a silent exit code costs a rebuild to read. */
    const struct { const char *name; bool ok; } checks[] = {
        {"layout", checkLayout()},
        {"jpeg-detail", checkJpegDetail()},
        {"sampled-jpeg", checkSampledJpeg()},
        {"tile-wire", checkTileWire()},
        {"gray-wire", checkGrayWire()},
        {"mid-gray", checkMidGray()},
    };
    for (const auto &check : checks)
        if (!check.ok) {
            fprintf(stderr, "test_picture: %s failed\n", check.name);
            return 1;
        }
    if (argc == 1)
        return 0;
    const auto args = app.arguments();
    if (args.size() == 4 && args[1] == "--decode-top") {
        QFile input(args[2]);
        if (!input.open(QIODevice::ReadOnly)) return 2;
        const auto top = decode(input.readAll(), 400);
        return !top.isNull() && top.save(args[3], "PNG") ? 0 : 3;
    }
    if (args.size() == 3 && args[1] == "--span-fallback")
        return checkSpanFallback(QDir(args[2])) ? 0 : 1;
    int quality = 0;
    if (args.size() == 5 && args[3] == "--jpeg-quality") {
        quality = args[4].toInt();
        if (quality < 1 || quality > 95)
            return 2;
    } else if (argc != 3) {
        return 2;
    }
    const std::array<int, 2> jpegQuality{quality, quality};
    const QDir source(app.arguments()[1]), output(app.arguments()[2]);
    if (output.exists() || !QDir().mkpath(output.absolutePath()))
        return 2;
    const auto pairs = source.entryList({"*-400.jpg"}, QDir::Files);
    if (pairs.isEmpty())
        return 2;
    QFile timing(output.filePath("timings.csv"));
    if (!timing.open(QIODevice::WriteOnly | QIODevice::Text)) return 2;
    QTextStream rows(&timing);
    rows << "sample,mode,backend,pair_ms\n";
    Imaging imaging(QCoreApplication::applicationDirPath() + "/models");
    try {
        QSet<QString> warmed;
        for (const auto &name : pairs) {
            const QString stem = name.chopped(8);
            Images raw, restored;
            for (int i = 0; i < 2; ++i) {
                const int width = i ? 320 : 400;
                QFile file(source.filePath(stem + QString("-%1.jpg").arg(width)));
                if (!file.open(QIODevice::ReadOnly))
                    return 3;
                raw[i] = decode(file.readAll(), width);
                if (raw[i].isNull())
                    return 3;
            }
            if (!compose(raw, 1).save(output.filePath(stem + "-raw.png"))) return 4;
            for (const QString &mode : QStringList{"fbcnn", "fbcnn-detail", "fbcnn-sr"}) {
                if (!warmed.contains(mode)) {
                    imaging.restorePair(raw, restored, mode, nullptr, nullptr, jpegQuality);
                    warmed.insert(mode);
                }
                for (int repeat = 0; repeat < 5; ++repeat) {
                    QElapsedTimer timer;
                    timer.start();
                    imaging.restorePair(raw, restored, mode, nullptr, nullptr, jpegQuality);
                    const double ms = timer.nsecsElapsed() / 1e6;
                    rows << stem << ',' << mode << ',' << imaging.pictureBackend(mode) << ',' << ms << '\n';
                }
                const int scale = usesSuperResolution(mode) ? 2 : 1;
                for (int i = 0; i < 2; ++i)
                    if (restored[i].size() != raw[i].size() * scale) return 5;
                if (!compose(restored, scale).save(output.filePath(stem + "-" + mode + ".png"))) return 4;
                if (mode == "fbcnn" && !compose(restored, 2).save(output.filePath(stem + "-fbcnn-2x.png")))
                    return 4;
                if (name == pairs.first()) {
                    const auto previous = restored[1].cacheKey();
                    imaging.restorePair({raw[0], QImage{}}, restored, mode, nullptr, nullptr, jpegQuality);
                    if (restored[1].cacheKey() != previous) return 5;
                }
            }
        }
        qInfo() << pairs.size() << "pairs" << imaging.pictureBackend("fbcnn") << imaging.pictureFallback("fbcnn");
    } catch (const std::exception &e) {
        qCritical() << e.what();
        return 5;
    }
    return 0;
}
