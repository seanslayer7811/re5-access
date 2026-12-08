// Steps the stage's goal markers don't show: partner boosts, co-op gates. Positions come from the stage's own
// interaction areas (analysis\actions.ps1 -> analysis\actions.txt), the order from the walkthrough
// (analysis\objectives-research.md). Locked doors (goal marker 1) and the keys lying in the stage
// (src\stage_keys.inc) are added by the guide itself: it leads to the door first, then to its key, then back.
// done: texts that finish the step, separated by |, matched without regard to case against anything the
// game shows. beyond (bx, bz, br): a place only reachable once the step is done (behind a gate): standing there
// finishes it. With neither, arriving finishes it. fetchKey: the key item this step gets (500h-5FFh); the step is
// needed exactly while that key still lies in the world (read from the game), so a checkpoint restart that puts
// the key back brings the step back. F6, or holding L3 for 2 s at the step, skips it.
struct StageStep { int stage; float x, y, z, radius; const char* name; const char* say; const char* done; float bx, bz, br; int fetchKey; };
static const StageStep kStageSteps[] = {
    // s102 Urban District (1-2). coop_jump area (3350-3706, -4028..-4448); the Old Building Key (509h) lies on the
    // roof above it at (2191, 459, -4263), where only Sheva gets. The gate by sungeki_end (885, -2071) opens only
    // after that (the 0.12 log: Push shown 20 times, never opened, before the boost). The blue door is the stage's
    // goal marker 1, so it comes from there.
    { 102, 3527, 0, -4225, 250, "Boost point",
      "Boost point. Stand by the wall here with Sheva next to you and press the Assist jump prompt to boost her up the broken ladder. She gets the Old Building Key on the roof. Then go on to the gate.",
      "found a key|old building key", 0, 0, 0, 0x509 },
    // The 0.13 log: the Push prompt shows at (850-880, -1860..-1980); the way on is through it, round to x 681
    // and up the alley north (681, -1797 .. -1609). Gates like this need the button tapped (mActGachaMass 20).
    { 102, 865, 0, -1920, 200, "Co-op gate",
      "The gate is right here, just south-west of you. Face it, and when Push shows, tap the action button over and over until it opens. Sheva has to push with you: if she isn't beside you, call her with the partner button and wait for her.",
      "", 685, -1700, 150, 0 },
};
