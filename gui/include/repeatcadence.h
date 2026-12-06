#ifndef CHIAKI_GUI_REPEATCADENCE_H
#define CHIAKI_GUI_REPEATCADENCE_H

#include <chiaki/repeatcadence.h>

// Classifies alternating large/small packets as a possible repeated-picture
// stream, e.g. a 30 fps game in a 60 fps Remote Play stream. Frame generation
// can skip those classified repeats to avoid interpolating identical inputs.
class RepeatCadenceDetector
{
public:
    // Feeds the compressed size of the next frame (0 = unknown, ignored).
    // Returns the compressed-size heuristic's repeat classification. Packet
    // size alone cannot establish whether two decoded pictures are identical.
    bool feed(size_t packet_size)
    {
        return chiaki_repeat_cadence_feed(&detector, packet_size);
    }

    // Stream frames per picture: 2 while every picture is repeated, else 1.
    int cadence() const { return chiaki_repeat_cadence_get(&detector); }
    size_t lastSize() const { return detector.last_size; }
    // Size of the last frame judged a new picture.
    size_t newPictureSize() const { return detector.last_new; }

    void reset() { chiaki_repeat_cadence_init(&detector); }

private:
    ChiakiRepeatCadenceDetector detector = {};
};

#endif // CHIAKI_GUI_REPEATCADENCE_H
