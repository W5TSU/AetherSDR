// Socket-free test for the cap on RADEEngine's receive backlog. Receive audio
// is queued to the engine's thread; an engine slower than real time (a Debug
// build, a busy CPU) let that queue grow without limit, and deactivating RADE
// then blocked the GUI while stop() waited behind all of it.
//
// The engine lives on this thread and the event loop isn't run while blocks
// are queued, which stands in for an engine that has fallen behind. No radio,
// socket, audio device or peer process is involved.
#include "core/RADEEngine.h"

#include <QCoreApplication>
#include <QByteArray>
#include <QSemaphore>
#include <QThread>

#include <cstdio>

using AetherSDR::RADEEngine;

namespace {
int failures = 0;
int checks = 0;

void check(bool passed, const char* name)
{
    ++checks;
    if (!passed) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", name);
    }
}

// 10 ms of 24 kHz stereo float32 silence.
constexpr int kBlockMs = 10;
const QByteArray kBlock(24 * kBlockMs * 2 * int(sizeof(float)), '\0');
constexpr int kBlocksThatFit = RADEEngine::kMaxRxBacklogMs / kBlockMs;

void backlogIsCapped()
{
    RADEEngine engine;
    for (int i = 0; i < 1000; ++i)
        engine.queueRxAudio(1, kBlock);
    check(engine.rxDroppedBlocks() == quint64(1000 - kBlocksThatFit),
          "blocks past kMaxRxBacklogMs are dropped and counted");

    // Once the engine catches up, there's room again.
    QCoreApplication::processEvents();
    engine.queueRxAudio(1, kBlock);
    check(engine.rxDroppedBlocks() == quint64(1000 - kBlocksThatFit),
          "a drained backlog accepts new blocks");
    QCoreApplication::processEvents();
}

#ifdef HAVE_RADE
// A started engine answers every block it decodes with rxSpeechReady
// (silence until it syncs), so the signal count shows what was decoded.
int decodedAfterQueueing(int channel, int blocks, bool discard)
{
    RADEEngine engine;
    if (!engine.start())
        return -1;
    int decoded = 0;
    QObject::connect(&engine, &RADEEngine::rxSpeechReady,
                     [&decoded](const QByteArray&) { ++decoded; });
    for (int i = 0; i < blocks; ++i)
        engine.queueRxAudio(channel, kBlock);
    if (discard)
        engine.discardQueuedRx();
    QCoreApplication::processEvents();
    engine.stop();
    return decoded;
}

void discardSkipsQueuedBlocks()
{
    check(decodedAfterQueueing(1, 10, false) == 10, "queued blocks are decoded");
    check(decodedAfterQueueing(2, 10, false) == 0,
          "queueing keeps the channel for feedRxAudio()'s filter");
    check(decodedAfterQueueing(1, 10, true) == 0,
          "discardQueuedRx() skips blocks already queued");
}

// The teardown order deactivateRADE() uses, on a real worker thread. The
// semaphore holds the worker so the whole backlog is waiting when stop() is
// queued behind it.
void stopSkipsBacklogOnWorker()
{
    QThread worker;
    RADEEngine engine;
    engine.moveToThread(&worker);
    worker.start();

    bool started = false;
    QMetaObject::invokeMethod(&engine, [&] { started = engine.start(); },
                              Qt::BlockingQueuedConnection);
    int decoded = 0;
    QObject::connect(&engine, &RADEEngine::rxSpeechReady, &engine,
                     [&decoded](const QByteArray&) { ++decoded; },
                     Qt::DirectConnection);

    QSemaphore hold;
    QMetaObject::invokeMethod(&engine, [&hold] { hold.acquire(); },
                              Qt::QueuedConnection);
    for (int i = 0; i < 1000; ++i)
        engine.queueRxAudio(1, kBlock);
    engine.discardQueuedRx();
    hold.release();

    auto* testThread = QThread::currentThread();
    QMetaObject::invokeMethod(&engine, [&] {
        engine.stop();
        engine.moveToThread(testThread);
    }, Qt::BlockingQueuedConnection);
    worker.quit();
    worker.wait();

    check(started && decoded == 0 && !engine.isActive(),
          "stop() on the worker doesn't decode the backlog first");
}
#endif
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    backlogIsCapped();
#ifdef HAVE_RADE
    discardSkipsQueuedBlocks();
    stopSkipsBacklogOnWorker();
#endif
    std::printf("%d/%d checks passed\n", checks - failures, checks);
    return failures == 0 ? 0 : 1;
}
