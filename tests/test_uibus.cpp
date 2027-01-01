#include "core/UiBus.h"

#include <doctest/doctest.h>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// kink 9: file-scope constexpr - MSVC rejects the implicit capture of a
// function-local constexpr inside the producer lambda below (C3493) while
// GCC accepts it.
constexpr int kPerProducer = 1000;

TEST_CASE("commands are delivered fifo without loss") {
    UiBus bus;
    bus.PostCommand(UiCommandType::OpenSettings, "a");
    bus.PostCommand(UiCommandType::Quit, "b");

    UiCommand command;
    REQUIRE(bus.PollCommand(command));
    CHECK(command.type == UiCommandType::OpenSettings);
    CHECK(command.payload == "a");
    REQUIRE(bus.PollCommand(command));
    CHECK(command.type == UiCommandType::Quit);
    CHECK_FALSE(bus.PollCommand(command));
}

TEST_CASE("concurrent producers never lose commands") {
    UiBus bus;
    constexpr int kProducers = 8;

    std::atomic<int> consumed{0};
    std::atomic<bool> stop{false};
    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p) {
        producers.emplace_back([&bus, p] {
            for (int i = 0; i < kPerProducer; ++i) {
                bus.PostCommand(UiCommandType::SetEnabled,
                                std::to_string(p) + ":" + std::to_string(i));
            }
        });
    }
    std::thread consumer([&] {
        UiCommand command;
        while (!stop.load() || bus.PollCommand(command)) {
            if (bus.PollCommand(command)) {
                consumed.fetch_add(1);
            }
        }
    });

    for (std::thread& producer : producers) {
        producer.join();
    }
    while (consumed.load() < kProducers * kPerProducer) {
        UiCommand command;
        if (bus.PollCommand(command)) {
            consumed.fetch_add(1);
        }
    }
    stop.store(true);
    consumer.join();

    CHECK(consumed.load() == kProducers * kPerProducer);
}

TEST_CASE("snapshot reads are never torn while a writer publishes") {
    StatusSnapshot snapshot;
    std::atomic<bool> stop{false};
    std::atomic<bool> torn{false};

    std::thread writer([&] {
        for (int i = 1; i <= 20000; ++i) {
            StatusSnapshotValue value;
            value.error_counter = i;
            std::snprintf(value.error_message, sizeof(value.error_message), "error-%d", i);
            value.state = i % 6;
            snapshot.Publish(value);
        }
        stop.store(true);
    });

    std::thread reader([&] {
        while (!stop.load()) {
            const StatusSnapshotValue value = snapshot.Read();
            if (value.error_counter == 0) {
                continue;
            }
            const int expected = value.error_counter;
            char buffer[64];
            std::snprintf(buffer, sizeof(buffer), "error-%d", expected);
            if (std::string(value.error_message) != buffer) {
                torn.store(true);
            }
        }
    });

    writer.join();
    reader.join();
    CHECK_FALSE(torn.load());

    const StatusSnapshotValue final_value = snapshot.Read();
    CHECK(final_value.error_counter == 20000);
    CHECK(std::string(final_value.error_message) == "error-20000");
}

TEST_CASE("snapshot publish and read round trip") {
    StatusSnapshot snapshot;
    StatusSnapshotValue value;
    value.state = 3;
    value.audio_level = 0.42f;
    value.error_code = 5;
    value.error_counter = 7;
    value.error_timestamp = 123456;
    value.mode = 2;
    value.enabled = true;
    std::snprintf(value.error_message, sizeof(value.error_message), "boom");
    snapshot.Publish(value);

    const StatusSnapshotValue read = snapshot.Read();
    CHECK(read.state == 3);
    CHECK(read.audio_level == doctest::Approx(0.42f));
    CHECK(read.error_code == 5);
    CHECK(read.mode == 2);
    CHECK(read.enabled);
    CHECK(std::string(read.error_message) == "boom");
}

// Issue #54: the engine-status line rides the UiBus snapshot (the fixed-size
// mirror of error_message's pattern) so the tray/GUI surfaces can read
// "cloud vs local, and why" without touching lwf.log.

TEST_CASE("#54: the engine status line round-trips through the snapshot") {
    StatusSnapshot snapshot;
    StatusSnapshotValue value;
    value.engine_valid = true;
    std::snprintf(value.engine_line, sizeof(value.engine_line),
                  "engine: local (fell back: provider=gnani error=timeout)");
    snapshot.Publish(value);

    const StatusSnapshotValue read = snapshot.Read();
    CHECK(read.engine_valid);
    CHECK(std::string(read.engine_line) ==
          "engine: local (fell back: provider=gnani error=timeout)");
}

TEST_CASE("#54: an engine line is absent until published and can be cleared") {
    StatusSnapshot snapshot;
    const StatusSnapshotValue initial = snapshot.Read();
    CHECK_FALSE(initial.engine_valid);
    CHECK(std::string(initial.engine_line).empty());

    StatusSnapshotValue value;
    value.engine_valid = true;
    std::snprintf(value.engine_line, sizeof(value.engine_line), "engine: cloud (gnani)");
    snapshot.Publish(value);
    CHECK(snapshot.Read().engine_valid);

    // A later publish with valid=false clears the line (a fresh session's
    // "no decision yet" must not keep showing the previous line).
    StatusSnapshotValue cleared;
    snapshot.Publish(cleared);
    const StatusSnapshotValue read = snapshot.Read();
    CHECK_FALSE(read.engine_valid);
    CHECK(std::string(read.engine_line).empty());
}

TEST_CASE("#54: snapshot reads are never torn while the engine line is republished") {
    StatusSnapshot snapshot;
    std::atomic<bool> stop{false};
    std::atomic<bool> torn{false};

    std::thread writer([&] {
        for (int i = 1; i <= 20000; ++i) {
            StatusSnapshotValue value;
            // state carries the same index as the line, so the reader can
            // reconstruct the expected pair from the snapshot itself.
            value.state = i;
            value.engine_valid = true;
            std::snprintf(value.engine_line, sizeof(value.engine_line), "engine-%d", i);
            snapshot.Publish(value);
        }
        stop.store(true);
    });

    std::thread reader([&] {
        while (!stop.load()) {
            const StatusSnapshotValue value = snapshot.Read();
            if (!value.engine_valid) {
                continue;
            }
            char buffer[64];
            std::snprintf(buffer, sizeof(buffer), "engine-%d", value.state);
            if (std::string(value.engine_line) != buffer) {
                torn.store(true);
            }
        }
    });

    writer.join();
    reader.join();
    CHECK_FALSE(torn.load());

    const StatusSnapshotValue final_value = snapshot.Read();
    CHECK(final_value.engine_valid);
    CHECK(std::string(final_value.engine_line) == "engine-20000");
}

// Issue #200: the seqlock ordering contract, exercised through every field.
// One writer publishes all ten StatusSnapshotValue fields from a single
// index and two readers rebuild the expected set from error_counter, so a
// snapshot mixing two publications is caught whichever field moved. The
// writer alternates engine_valid so the flag/line pair is republished
// through both transitions. x86's total store order hides the bug this
// guards (a data store visible before the odd "writing" marker), so this
// case cannot fail on an x86_64 runner. The arm64 CI leg is defined in
// PR #199 (feat/issue-89-arm64-package), not in this branch's ci.yml, so
// until that leg is on main the ordering is established by the
// memory-model argument in src/core/UiBus.cpp; this case is the witness
// that can only fail on arm64 without the fix, and it names the mixed
// fields if it does.
TEST_CASE("#200: a snapshot read through every field is never torn while a writer publishes") {
    StatusSnapshot snapshot;
    std::atomic<bool> stop{false};
    std::atomic<bool> torn{false};
    std::mutex witness_mutex;
    StatusSnapshotValue witness{};

    const auto check = [&](const StatusSnapshotValue& value) {
        if (value.error_counter == 0) {
            return;  // nothing published yet
        }
        const int index = value.error_counter;
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "error-%d", index);
        const bool message_ok = std::string(value.error_message) == buffer;
        std::snprintf(buffer, sizeof(buffer), "engine-%d", index);
        const bool engine_ok = value.engine_valid
                                   ? std::string(value.engine_line) == buffer
                                   : std::string(value.engine_line).empty();
        const bool consistent = value.state == index
                                && value.audio_level == static_cast<float>(index) / 4.0f
                                && value.error_code == index
                                && value.error_timestamp == static_cast<std::int64_t>(index) * 1000
                                && value.mode == index % 3
                                && value.enabled == (index % 2 == 0)
                                && message_ok
                                && engine_ok;
        if (!consistent) {
            std::lock_guard<std::mutex> lock(witness_mutex);
            if (!torn.exchange(true)) {
                witness = value;
            }
        }
    };

    std::thread writer([&] {
        for (int i = 1; i <= 20000; ++i) {
            StatusSnapshotValue value;
            value.state = i;
            value.audio_level = static_cast<float>(i) / 4.0f;
            value.error_code = i;
            value.error_counter = i;
            value.error_timestamp = static_cast<std::int64_t>(i) * 1000;
            value.mode = i % 3;
            value.enabled = (i % 2 == 0);
            std::snprintf(value.error_message, sizeof(value.error_message), "error-%d", i);
            value.engine_valid = (i % 3 != 0);
            std::snprintf(value.engine_line, sizeof(value.engine_line), "engine-%d", i);
            snapshot.Publish(value);
        }
        stop.store(true);
    });

    std::thread reader_a([&] {
        while (!stop.load()) {
            check(snapshot.Read());
        }
    });
    std::thread reader_b([&] {
        while (!stop.load()) {
            check(snapshot.Read());
        }
    });

    writer.join();
    reader_a.join();
    reader_b.join();

    CHECK_FALSE(torn.load());
    if (torn.load()) {
        MESSAGE("first torn snapshot: state=" << witness.state
                << " audio_level=" << witness.audio_level
                << " error_code=" << witness.error_code
                << " error_counter=" << witness.error_counter
                << " error_timestamp=" << witness.error_timestamp
                << " mode=" << witness.mode << " enabled=" << witness.enabled
                << " error_message=" << witness.error_message
                << " engine_valid=" << witness.engine_valid
                << " engine_line=" << witness.engine_line);
    }

    const StatusSnapshotValue final_value = snapshot.Read();
    CHECK(final_value.error_counter == 20000);
    CHECK(std::string(final_value.error_message) == "error-20000");
    CHECK(std::string(final_value.engine_line) == "engine-20000");
}

// Issue #200: the status lines cross the snapshot as per-byte atomics and
// are copied back into plain char arrays at the API boundary. The copy keeps
// every character but the last and always terminates, so a caller that builds
// a std::string from the buffer never runs past it - even when the published
// buffer is full to its last byte (a state snprintf cannot produce, so the
// arrays are filled directly here).
TEST_CASE("#200: a full status line is terminated at the API boundary") {
    constexpr std::size_t kContent = sizeof(StatusSnapshotValue::error_message) - 1;

    StatusSnapshot snapshot;
    StatusSnapshotValue full;
    std::memset(full.error_message, 'm', sizeof(full.error_message));
    std::memset(full.engine_line, 'e', sizeof(full.engine_line));
    full.engine_valid = true;
    snapshot.Publish(full);

    const StatusSnapshotValue read = snapshot.Read();
    CHECK(read.error_message[kContent] == '\0');
    CHECK(std::string(read.error_message) == std::string(kContent, 'm'));
    CHECK(read.engine_line[kContent] == '\0');
    CHECK(std::string(read.engine_line) == std::string(kContent, 'e'));

    // A line that fits exactly (kContent characters plus the terminator)
    // round-trips whole.
    StatusSnapshotValue exact;
    std::snprintf(exact.error_message, sizeof(exact.error_message), "%s",
                  std::string(kContent, 'x').c_str());
    snapshot.Publish(exact);
    const StatusSnapshotValue exact_read = snapshot.Read();
    CHECK(std::string(exact_read.error_message) == std::string(kContent, 'x'));
}

TEST_CASE("GUI-12: Sleep and Wake commands round-trip FIFO via UiBus") {
    UiBus bus;
    bus.PostCommand(UiCommandType::Sleep);
    bus.PostCommand(UiCommandType::Wake);
    UiCommand cmd{};
    REQUIRE(bus.PollCommand(cmd));
    CHECK(cmd.type == UiCommandType::Sleep);
    REQUIRE(bus.PollCommand(cmd));
    CHECK(cmd.type == UiCommandType::Wake);
    CHECK_FALSE(bus.PollCommand(cmd));
}
