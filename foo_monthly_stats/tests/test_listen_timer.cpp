// test_listen_timer.cpp – Unit tests for the listening time (no SDK)

#include "../catch2/catch_amalgamated.hpp"
#include "../listen_timer.h"

namespace
{
    // Plays from one position to another with one update per second
    void playFrom(fms::ListenTimer &timer, int from, int to, double &now)
    {
        for (int position = from + 1; position <= to; ++position)
            timer.tick(position, ++now);
    }
}

TEST_CASE("Listening time ignores skipped parts and counts repeated ones", "[time]")
{
    fms::ListenTimer timer;
    double now = 1000;
    timer.start(now);

    SECTION("straight through")
    {
        playFrom(timer, 0, 240, now);
        CHECK(timer.seconds() == 240);
    }
    SECTION("jump to the end")
    {
        playFrom(timer, 0, 5, now);
        timer.seek(230, now);
        playFrom(timer, 230, 240, now);
        CHECK(timer.seconds() == 15);
    }
    SECTION("rewind")
    {
        playFrom(timer, 0, 100, now);
        timer.seek(0, now);
        playFrom(timer, 0, 100, now);
        CHECK(timer.seconds() == 200);
    }
    SECTION("pause")
    {
        playFrom(timer, 0, 10, now);
        now += 600;
        playFrom(timer, 10, 20, now);
        CHECK(timer.seconds() == 20);
    }
    SECTION("resumed mid-track without a seek notification")
    {
        timer.tick(180, ++now);
        playFrom(timer, 180, 190, now);
        CHECK(timer.seconds() == 10);
    }
    SECTION("updates delayed by a busy window")
    {
        playFrom(timer, 0, 10, now);
        now += 60;
        timer.tick(70, now);
        CHECK(timer.seconds() == 70);
    }
    SECTION("a new track starts from zero")
    {
        playFrom(timer, 0, 10, now);
        timer.start(now);
        CHECK(timer.seconds() == 0);
    }
}
