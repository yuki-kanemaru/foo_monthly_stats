#pragma once
// listen_timer.h
// Adds up how long a track was actually heard, from playback position updates.
// Must stay independent of the foobar2000 SDK so it can be unit tested.

namespace fms
{
    // Positions and clock values are in seconds. The clock must never run backwards.
    class ListenTimer
    {
    public:
        void start(double now)
        {
            m_seconds = 0;
            m_position = 0;
            m_clock = now;
        }

        // Regular position update (about once per second while playing)
        void tick(double position, double now)
        {
            // More progress than the clock allows means the position jumped without a seek
            // notification, e.g. when playback resumes mid-track after a restart.
            const double advanced = position - m_position;
            if (advanced > 0 && advanced <= now - m_clock + kSlack)
                m_seconds += advanced;
            seek(position, now);
        }

        void seek(double position, double now)
        {
            m_position = position;
            m_clock = now;
        }

        double seconds() const { return m_seconds; }

    private:
        static constexpr double kSlack = 5.0;

        double m_seconds = 0;
        double m_position = 0;
        double m_clock = 0;
    };
} // namespace fms
