#include <keel/base/thread.hpp>
#include <keel/rt/inbox.hpp>
#include <keel/rt/mailbox.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <atomic>
#include <cstdio>
#include <vector>

using namespace keel::base;
using namespace keel::rt;

namespace {

struct Edit {
    uint32_t producer;
    uint32_t index;
};

struct InboxProducer {
    Inbox<Edit>* inbox;
    Inbox<Edit>::ProducerId id;
    uint32_t count;
};

void inboxProducerEntry(void* context) noexcept {
    auto* state = static_cast<InboxProducer*>(context);
    for (uint32_t i = 0; i < state->count; ++i) {
        while (!state->inbox->push(state->id, Edit{static_cast<uint32_t>(state->id), i})) {
            yieldThread();
        }
    }
}

/// A producer that never yields: it retries a full lane at once, so it keeps pace with the consumer.
void spinningProducerEntry(void* context) noexcept {
    auto* state = static_cast<InboxProducer*>(context);
    for (uint32_t i = 0; i < state->count; ++i) {
        while (!state->inbox->push(state->id, Edit{static_cast<uint32_t>(state->id), i})) {
        }
    }
}

struct Pair {
    uint64_t a = 0;
    uint64_t b = 0;
};

struct MailboxWriter {
    Mailbox<Pair>* mailbox;
    uint64_t count;
};

void mailboxWriterEntry(void* context) noexcept {
    auto* state = static_cast<MailboxWriter*>(context);
    for (uint64_t i = 1; i <= state->count; ++i) {
        state->mailbox->publish(Pair{i, i * 2});
    }
}

} // namespace

KEEL_TEST(inbox_registers_producers_and_orders_by_sequence) {
    const NonRealtime nrt;
    Inbox<Edit> inbox(nrt, 2, 8);
    KEEL_REQUIRE(inbox.valid());
    const auto first = inbox.registerProducer();
    const auto second = inbox.registerProducer();
    KEEL_CHECK_EQ(first, 0);
    KEEL_CHECK_EQ(second, 1);
    KEEL_CHECK_EQ(inbox.registerProducer(), -1); // no lanes left

    KEEL_CHECK(inbox.push(first, Edit{0, 0}));
    KEEL_CHECK(inbox.push(second, Edit{1, 0}));
    KEEL_CHECK(inbox.push(first, Edit{0, 1}));
    KEEL_CHECK_EQ(inbox.pending(), 3u);

    std::vector<Edit> drained;
    const uint32_t count = inbox.drain([&](Edit& edit) { drained.push_back(edit); });
    KEEL_CHECK_EQ(count, 3u);
    KEEL_REQUIRE_EQ(drained.size(), std::size_t{3});
    KEEL_CHECK_EQ(drained[0].producer, 0u);
    KEEL_CHECK_EQ(drained[1].producer, 1u);
    KEEL_CHECK_EQ(drained[2].producer, 0u);
    KEEL_CHECK_EQ(drained[2].index, 1u);
    KEEL_CHECK_EQ(inbox.pending(), 0u);

    for (uint32_t i = 0; i < 8; ++i) {
        KEEL_CHECK(inbox.push(first, Edit{0, i}));
    }
    KEEL_CHECK(!inbox.push(first, Edit{0, 8})); // lane full: dropped with a count
    KEEL_CHECK_EQ(inbox.dropped(), 1u);
}

KEEL_TEST(inbox_merges_concurrent_producers) {
    const NonRealtime nrt;
    Inbox<Edit> inbox(nrt, 3, 64);
    InboxProducer producers[3];
    Thread threads[3];
    for (uint32_t i = 0; i < 3; ++i) {
        producers[i] = InboxProducer{&inbox, inbox.registerProducer(), 5000};
        KEEL_REQUIRE(producers[i].id >= 0);
    }
    for (uint32_t i = 0; i < 3; ++i) {
        KEEL_REQUIRE(threads[i].start(nrt, "keel-inbox-producer", &inboxProducerEntry, &producers[i]).ok());
    }

    uint32_t nextIndex[3] = {0, 0, 0};
    uint32_t received = 0;
    uint32_t outOfOrder = 0;
    while (received < 15000) {
        const uint32_t count = inbox.drain([&](Edit& edit) {
            if (edit.index != nextIndex[edit.producer]) {
                ++outOfOrder;
            }
            nextIndex[edit.producer] = edit.index + 1;
        });
        received += count;
        if (count == 0) {
            yieldThread();
        }
    }
    for (Thread& thread : threads) {
        thread.join(nrt);
    }
    KEEL_CHECK_EQ(outOfOrder, 0u); // per-producer order is preserved across the merge
    KEEL_CHECK_EQ(received, 15000u);
    // dropped() counts rejected pushes; the producers above retry after a rejection, so the
    // count reflects lane pressure, not lost items.
    KEEL_CHECK_EQ(inbox.pending(), 0u);
}

KEEL_TEST(inbox_drain_takes_only_what_was_pending_when_it_began) {
    // The 2026-09-30 review: drain() looped until every lane was empty, so a producer that kept
    // pace with the consumer held it in one drain for as long as it kept producing - unbounded work
    // for the realtime consumer the inbox is built for. Bounded at entry, no drain takes more than
    // the lanes can hold, however fast the producer refills them.
    const NonRealtime nrt;
    constexpr uint32_t kCapacity = 64;
    constexpr uint32_t kItems = 1000000;
    Inbox<Edit> inbox(nrt, 1, kCapacity);
    InboxProducer producer{&inbox, inbox.registerProducer(), kItems};
    KEEL_REQUIRE(producer.id >= 0);
    Thread thread;
    KEEL_REQUIRE(thread.start(nrt, "keel-inbox-spinner", &spinningProducerEntry, &producer).ok());
    uint32_t received = 0;
    uint32_t largest = 0;
    uint32_t drains = 0;
    uint32_t next = 0;
    uint32_t outOfOrder = 0;
    while (received < kItems) {
        const uint32_t count = inbox.drain([&](Edit& edit) {
            outOfOrder += edit.index != next ? 1u : 0u;
            next = edit.index + 1;
        });
        received += count;
        largest = count > largest ? count : largest;
        ++drains;
    }
    thread.join(nrt);
    std::printf("    %u items through a %u-item lane in %u drains: the largest drain took %u\n", kItems, kCapacity, drains,
                largest);
    KEEL_CHECK(largest <= kCapacity);
    KEEL_CHECK_EQ(outOfOrder, 0u);
    KEEL_CHECK_EQ(received, kItems);
}

KEEL_TEST(mailbox_delivers_latest_value_only) {
    Mailbox<Pair> mailbox(Pair{0, 0});
    Pair value;
    KEEL_CHECK(!mailbox.read(value)); // nothing published yet
    KEEL_CHECK_EQ(value.a, 0u);
    mailbox.publish(Pair{1, 2});
    mailbox.publish(Pair{2, 4});
    mailbox.publish(Pair{3, 6});
    KEEL_CHECK(mailbox.hasNew());
    KEEL_CHECK(mailbox.read(value));
    KEEL_CHECK_EQ(value.a, 3u);
    KEEL_CHECK_EQ(value.b, 6u);
    KEEL_CHECK(!mailbox.read(value)); // no newer value
    KEEL_CHECK_EQ(value.a, 3u);
    mailbox.publish(Pair{4, 8});
    KEEL_CHECK_EQ(mailbox.latest().a, 4u);
    KEEL_CHECK(!mailbox.hasNew());
}

KEEL_TEST(mailbox_publish_read_are_realtime_safe) {
    Mailbox<Pair> mailbox;
    Pair value;
    KEEL_CHECK_REALTIME_SAFE("Mailbox publish/read", [&]() noexcept {
        for (uint64_t i = 0; i < 1000; ++i) {
            mailbox.publish(Pair{i, i});
            static_cast<void>(mailbox.read(value));
        }
    });
    KEEL_CHECK_EQ(value.a, 999u);
}

KEEL_TEST(mailbox_never_tears_across_threads) {
    const NonRealtime nrt;
    Mailbox<Pair> mailbox;
    MailboxWriter state{&mailbox, 300000};
    Thread writer;
    KEEL_REQUIRE(writer.start(nrt, "keel-mailbox-writer", &mailboxWriterEntry, &state).ok());

    uint64_t torn = 0;
    uint64_t regressions = 0;
    uint64_t lastA = 0;
    Pair value;
    while (lastA < state.count) {
        if (mailbox.read(value)) {
            if (value.b != value.a * 2) {
                ++torn;
            }
            if (value.a < lastA) {
                ++regressions;
            }
            lastA = value.a;
        }
    }
    writer.join(nrt);
    KEEL_CHECK_EQ(torn, 0u);
    KEEL_CHECK_EQ(regressions, 0u);
    KEEL_CHECK_EQ(lastA, state.count);
}
