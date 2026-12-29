#include "rtc/datachannel/delivery_inbox.h"

#include <algorithm>
#include <iostream>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool ok, const std::string &what) {
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (!ok) {
        ++g_failures;
    }
}

protocol::Delivery Numbered(uint64_t number, uint64_t oldest = 1,
                            const std::string &session = "s") {
    protocol::Delivery delivery;
    delivery.set_session(session);
    delivery.set_number(number);
    delivery.set_oldest(oldest);
    if (number > 0) {
        delivery.mutable_packet()->set_raw(std::to_string(number));
    }
    return delivery;
}

std::string Join(const std::vector<protocol::Packet> &packets) {
    std::string out;
    for (const auto &packet : packets) {
        out += (out.empty() ? "" : " ") + packet.raw();
    }
    return out;
}

// Such as "2 +4 +5".
std::string State(const DeliveryInbox::Taken &taken) {
    if (!taken.confirm) {
        return "silent";
    }
    if (taken.confirm->unknown()) {
        return "unknown";
    }
    std::string out = std::to_string(taken.confirm->number());
    for (auto held : taken.confirm->held()) {
        out += " +" + std::to_string(held);
    }
    return out;
}

void TestOrder() {
    std::cout << "order" << std::endl;
    DeliveryInbox inbox;
    Check(State(inbox.Take(Numbered(1), "a", "p")) == "unknown",
          "nothing runs before the session opens");
    Check(State(inbox.Take(Numbered(0), "a", "p")) == "0", "opens");
    auto taken = inbox.Take(Numbered(1), "a", "p");
    Check(Join(taken.ready) == "1" && State(taken) == "1", "the first runs");
    taken = inbox.Take(Numbered(1), "a", "p");
    Check(taken.ready.empty() && State(taken) == "1", "sent again: confirmed, not run");
    taken = inbox.Take(Numbered(3), "a", "p");
    Check(taken.ready.empty() && State(taken) == "1 +3", "one ahead waits");
    taken = inbox.Take(Numbered(4), "a", "p");
    Check(taken.ready.empty() && State(taken) == "1 +3 +4", "so does the next");
    taken = inbox.Take(Numbered(2), "a", "p");
    Check(Join(taken.ready) == "2 3 4" && State(taken) == "4", "the missing one lets them go");
    Check(State(inbox.Take(Numbered(0), "a", "p")) == "4", "opened again: keeps its numbers");
    const auto far = 4 + DeliveryInbox::kWindow;
    Check(State(inbox.Take(Numbered(far + 1), "a", "p")) == "4", "too far ahead: not kept");
    Check(State(inbox.Take(Numbered(far), "a", "p")) == "4 +" + std::to_string(far),
          "in the window: kept");
}

void TestGivenUp() {
    std::cout << "given up" << std::endl;
    DeliveryInbox inbox;
    inbox.Take(Numbered(0), "a", "p");
    inbox.Take(Numbered(2), "a", "p");
    inbox.Take(Numbered(4), "a", "p");
    auto taken = inbox.Take(Numbered(5, 3), "a", "p");
    Check(taken.ready.empty() && State(taken) == "2 +4 +5", "drops what it gave up, waits for 3");
    taken = inbox.Take(Numbered(0, 4), "a", "p");
    Check(Join(taken.ready) == "4 5" && State(taken) == "5", "gives up on 3: the rest runs");
    Check(inbox.Take(Numbered(3, 3), "a", "p").ready.empty(), "3 comes late: does not run");
}

void TestOwner() {
    std::cout << "owner" << std::endl;
    DeliveryInbox inbox;
    inbox.Take(Numbered(0), "a", "p");
    inbox.Take(Numbered(0, 1, "other"), "b", "p");
    auto taken = inbox.Take(Numbered(1), "b", "p");
    Check(taken.ready.empty() && State(taken) == "silent", "nobody else can use a session");
    inbox.Take(Numbered(2), "a", "p");
    inbox.Forget("a");
    taken = inbox.Take(Numbered(1), "a", "p");
    Check(taken.ready.empty() && State(taken) == "unknown", "lost control: nothing runs any more");
    Check(Join(inbox.Take(Numbered(1, 1, "other"), "b", "p").ready) == "1", "the others go on");
    Check(State(DeliveryInbox().Take(Numbered(7, 5), "a", "p")) == "unknown",
          "restarted: nothing runs");
    Check(State(inbox.Take(Numbered(0, 1, ""), "a", "p")) == "silent", "no session name: ignored");
}

void TestManySessions() {
    std::cout << "many sessions" << std::endl;
    DeliveryInbox inbox;
    inbox.Take(Numbered(0, 1, "used"), "", "p");
    inbox.Take(Numbered(0, 1, "idle"), "", "p");
    for (size_t i = 0; i < DeliveryInbox::kMaxSessions - 1; ++i) {
        inbox.Take(Numbered(1, 1, "used"), "", "p");
        inbox.Take(Numbered(0, 1, "new" + std::to_string(i)), "", "p");
    }
    Check(State(inbox.Take(Numbered(1, 1, "used"), "", "p")) == "1", "keeps the one in use");
    Check(State(inbox.Take(Numbered(1, 1, "idle"), "", "p")) == "unknown", "forgets the idle one");
}

void TestLeave() {
    std::cout << "leave" << std::endl;
    DeliveryInbox inbox;
    inbox.Take(Numbered(0, 1, "open"), "", "open");
    for (size_t i = 0; i < 2 * DeliveryInbox::kMaxSessions; ++i) {
        auto id = std::to_string(i);
        inbox.Take(Numbered(0, 1, id), "", id);
        inbox.Leave(id);
    }
    Check(State(inbox.Take(Numbered(1, 1, "open"), "", "open")) == "1",
          "the one that is still connected stays");
    Check(State(inbox.Take(Numbered(1, 1, "127"), "", "again")) == "1",
          "the last to leave can go on");
    Check(State(inbox.Take(Numbered(1, 1, "123"), "", "again")) == "unknown",
          "the ones before are gone");
}

void TestStream() {
    std::cout << "stream" << std::endl;
    DeliveryInbox inbox;
    inbox.Take(Numbered(0), "a", "p");
    std::vector<protocol::Delivery> packets;
    auto add = [&packets]() {
        packets.push_back(Numbered(packets.size() + 1));
        auto *stream = packets.back().mutable_packet()->mutable_stream();
        stream->set_stream_id("big");
        return stream;
    };
    add()->mutable_header()->set_total_length(6);
    for (int i = 0; i < 3; ++i) {
        auto *chunk = add()->mutable_chunk();
        chunk->set_offset(i * 2);
        chunk->set_data(std::string(2, static_cast<char>('a' + i)));
    }
    add()->mutable_trailer();
    packets.push_back(Numbered(6));

    std::reverse(packets.begin(), packets.end());
    std::vector<protocol::Packet> got;
    for (const auto &packet : packets) {
        for (auto &ready : inbox.Take(packet, "a", "p").ready) {
            got.push_back(std::move(ready));
        }
    }
    Check(Join(got) == "aabbcc 6", "comes out whole, before the packet after it");
}

// Loses, repeats and reorders packets both ways.
void TestBadNetwork(int loss, unsigned seed) {
    constexpr uint64_t kCount = 1000;
    std::mt19937 random(seed);
    auto chance = [&random](int percent) {
        return static_cast<int>(random() % 100) < percent;
    };
    DeliveryInbox inbox;
    inbox.Take(Numbered(0), "a", "p");

    uint64_t last = 0;
    std::set<uint64_t> held;
    std::vector<protocol::Delivery> wire;
    std::vector<uint64_t> got;
    int rounds = 0;
    for (; last < kCount && rounds < 100000; ++rounds) {
        for (auto n = last + 1; n <= std::min(kCount, last + DeliveryInbox::kWindow); ++n) {
            if (!held.contains(n)) {
                wire.push_back(Numbered(n, last + 1));
            }
        }
        std::shuffle(wire.begin(), wire.end(), random);
        std::vector<protocol::Delivery> late;
        for (const auto &packet : wire) {
            if (chance(loss)) {
                continue;
            }
            if (chance(10)) {
                late.push_back(packet);
            }
            auto taken = inbox.Take(packet, "a", "p");
            for (const auto &ready : taken.ready) {
                got.push_back(std::stoull(ready.raw()));
            }
            if (!chance(loss) && taken.confirm->number() >= last) {
                last = taken.confirm->number();
                held = {taken.confirm->held().begin(), taken.confirm->held().end()};
            }
        }
        wire = std::move(late);
    }
    bool in_order = got.size() == kCount;
    for (size_t i = 0; in_order && i < got.size(); ++i) {
        in_order = got[i] == i + 1;
    }
    Check(in_order, std::to_string(loss) + "% loss: 1000 packets, each once and in order, " +
                        std::to_string(rounds) + " rounds");
}

} // namespace

int main() {
    TestOrder();
    TestGivenUp();
    TestOwner();
    TestManySessions();
    TestLeave();
    TestStream();
    std::cout << "bad network" << std::endl;
    for (int loss : {0, 5, 15, 30, 60}) {
        TestBadNetwork(loss, 7 + loss);
    }
    std::cout << (g_failures ? "FAILED" : "all passed") << std::endl;
    return g_failures ? 1 : 0;
}
