#pragma once

// Decides when the user is back at the computer after a rest, from one flag per
// tick saying whether input was seen. One sign of input is not enough: the idle
// counter can be reset while nobody is there (the desktop waking up, a device
// sending a blip), and that must not play the end-of-break chimes into the
// user's rest. The user is back after a second run of input that follows the
// first within a few seconds, or once input has kept going for several seconds
// in a row. A second run a minute later does not count: a stray touch now and
// then would otherwise release the held chimes long after the user went back to
// resting.
class ReturnDetector
{
public:
    static constexpr int kBursts = 2;
    static constexpr int kSteadyTicks = 5;
    static constexpr int kMaxPauseTicks = 15; // longest pause between two runs (a tick is a second)

    // Starts watching again: the user is not back yet.
    void restart() { *this = ReturnDetector(); }

    // One tick. True once the user is back.
    bool update(bool inputSeen)
    {
        if (inputSeen) {
            if (!m_inputBefore) {
                // A run after a long pause does not go with the earlier one.
                if (m_pauseTicks > kMaxPauseTicks)
                    m_bursts = 0;
                ++m_bursts;
            }
            ++m_steadyTicks;
            m_pauseTicks = 0;
        } else {
            m_steadyTicks = 0;
            ++m_pauseTicks;
        }
        m_inputBefore = inputSeen;
        return m_bursts >= kBursts || m_steadyTicks >= kSteadyTicks;
    }

    int bursts() const { return m_bursts; }
    int steadyTicks() const { return m_steadyTicks; }

private:
    int m_bursts = 0;        // runs of input that count since restart()
    int m_steadyTicks = 0;   // ticks of input in a row
    int m_pauseTicks = 0;    // ticks without input since the last tick with input
    bool m_inputBefore = false;
};
