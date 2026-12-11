#include "EventLogger.h"
#include <FS.h>
#include <cassert>
#include <sstream>
#include <thread>
#include <vector>

TestSerial Serial;

int main() {
    fs::FS fs;
    EventLogger logger;
    assert(!logger.enablePersistence(fs, nullptr));
    assert(!logger.enablePersistence(fs, "relative"));
    assert(!logger.enablePersistence(fs, "/log", 0));
    assert(!logger.enablePersistence(fs, "/log", 100, 0));
    fs.failOpen = true;
    assert(!logger.enablePersistence(fs, "/log"));
    fs.failOpen = false;

    EventLogger::Event sample(0, time(nullptr), "one", EventLogger::Status::INFO, 0, "", 1);
    const size_t lineSize = logger.formatEvent(sample).length() + 1;
    assert(logger.enablePersistence(fs, "/log", lineSize * 2, 2));
    logger.log("one");
    logger.log("two");
    const std::string first = fs.files["/log"];
    assert(first.size() == lineSize * 2);
    logger.log("tri");
    assert(fs.files["/log.old"] == first);
    logger.log("fou");
    const std::string second = fs.files["/log"];
    logger.log("fiv");
    assert(fs.files["/log.old.1"] == first);
    assert(fs.files["/log.old"] == second);
    logger.log("six");
    const std::string third = fs.files["/log"];
    logger.log("sev");
    assert(fs.files["/log.old.1"] == second);
    assert(fs.files["/log.old"] == third);
    logger.log("egt");

    logger.disablePersistence();
    const std::string active = fs.files["/log"];
    logger.log("off");
    assert(fs.files["/log"] == active);
    assert(logger.enablePersistence(fs, "/log", lineSize * 2, 1));
    logger.setStatusEnabled(EventLogger::Status::DEBUG, false);
    logger.log("hidden", EventLogger::Status::DEBUG);
    assert(fs.files["/log"] == active);

    fs.failRemove = true;
    logger.log("bad");
    assert(logger.getPersistenceErrorCount() == 1);
    assert(fs.files["/log"] == active);
    fs.failRemove = false;
    fs.failRename = true;
    logger.log("bad");
    assert(logger.getPersistenceErrorCount() == 2);
    assert(fs.files["/log"] == active);
    fs.failRename = false;

    fs::FS restartFs;
    {
        EventLogger beforeReset;
        assert(beforeReset.enablePersistence(restartFs, "/restart", lineSize));
        beforeReset.log("one");
    }
    const std::string before = restartFs.files["/restart"];
    {
        EventLogger afterReset;
        assert(afterReset.enablePersistence(restartFs, "/restart", lineSize));
        afterReset.log("two");
        assert(restartFs.files["/restart.old"] == before);
        const std::string secondSession = restartFs.files["/restart"];
        afterReset.log("tri");
        assert(restartFs.files["/restart.old"] == secondSession);
        assert(!restartFs.exists("/restart.old.1"));
    }

    fs::FS shortFs;
    EventLogger shortLogger;
    assert(shortLogger.enablePersistence(shortFs, "/short", 1));
    shortLogger.log("too long");
    assert(shortLogger.getPersistenceErrorCount() == 1);
    assert(shortFs.files["/short"].empty());

    fs::FS failingFs;
    EventLogger failingLogger;
    assert(failingLogger.enablePersistence(failingFs, "/failure"));
    failingFs.failWrite = true;
    failingLogger.log("partial");
    assert(failingLogger.getPersistenceErrorCount() == 1);
    assert(!failingFs.files["/failure"].empty());
    failingFs.failWrite = false;
    failingFs.failOpen = true;
    failingLogger.log("open failed");
    assert(failingLogger.getPersistenceErrorCount() == 2);

    fs::FS concurrentFs;
    EventLogger concurrentLogger;
    assert(concurrentLogger.enablePersistence(concurrentFs, "/concurrent"));
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&concurrentLogger]() {
            for (int j = 0; j < 50; ++j) concurrentLogger.log("concurrent");
        });
    }
    for (auto& thread : threads) thread.join();
    std::istringstream lines(concurrentFs.files["/concurrent"]);
    std::string line;
    int expected = 1;
    while (std::getline(lines, line)) {
        assert(line.rfind("#" + std::to_string(expected) + " ", 0) == 0);
        ++expected;
    }
    assert(expected == 201);
    assert(concurrentLogger.getPersistenceErrorCount() == 0);
}
