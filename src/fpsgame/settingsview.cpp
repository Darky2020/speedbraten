// The settings screen (/settings): every speedbraten setting as a row in a card, cards grouped
// into pages, with a search over labels, sections and synonyms that forgives one typo.

#include "game.h"
#include "sbcompat.h"

extern int mainmenu;
extern const char *getkeyname(int code);

namespace game
{
    using sbui::box;
    using sbui::pt;

    namespace profilesui
    {
        extern float tag(const char *var, const char *var2, const char *action, float x, float cy, bool draw);
        extern float pickerwidth(float size);
        extern void picker(const box &b, float size);
        extern bool pickermenu();
        extern void page(float x, float y, float w, float h);
        extern bool back();
        extern void opened();
    }

    enum { G_DISPLAY = 0, G_GHOSTS, G_RUNS, G_PRACTICE, G_CONTROLS, G_REPLAYS, G_ONLINE, G_PROFILES, NUMGROUPS };
    static const char * const groupnames[NUMGROUPS] = { "Display", "Ghosts", "Runs", "Practice", "Controls", "Replays", "Online", "Profiles" };

    enum
    {
        C_NONE = 0,
        C_TOGGLE,   // on/off var
        C_STEPS,    // − value + by step; fmt shows the value
        C_FIELD,    // a typed number; fmt shows it
        C_SLIDER,   // a bar over the var's range; fmt shows the value
        C_PILLS,    // choices in fmt, the var holds the index
        C_PILLVALS, // choices in fmt, the var holds the number shown
        C_COLOUR,   // swatch, hex field and picker
        C_KEYS,     // keys bound to the action in the name
        C_BUTTON,   // runs the name, labelled fmt
        C_TEXT,     // a string var typed in
        C_SPECIAL   // drawn by special(); step holds which
    };

    enum
    {
        SP_BANDS = 1, SP_GHOSTSOURCE, SP_GHOSTLABEL, SP_RACESTART, SP_SPLITSETS, SP_SPLITSETNAME, SP_SPLITEDIT,
        SP_PICTURES, SP_HUBSTATUS, SP_WITNESSSTATUS, SP_BOUNCEFREEZE, SP_STUCKSCAN, SP_RENDERCUSTOM, SP_FFMPEG
    };

    struct settingrow
    {
        int group;
        const char *section, *label;
        int type1; const char *name1; float step1; const char *fmt1;
        int type2; const char *name2; float step2; const char *fmt2;
        const char *synonyms, *tip;
    };

#define ROW(g, sec, label, t, n, s, f, syn, tip) { g, sec, label, t, n, s, f, C_NONE, NULL, 0, NULL, syn, tip }
#define ROW2(g, sec, label, t, n, s, f, t2, n2, s2, f2, syn, tip) { g, sec, label, t, n, s, f, t2, n2, s2, f2, syn, tip }
#define SPECIAL(g, sec, label, sp, var, syn, tip) { g, sec, label, C_SPECIAL, var, sp, NULL, C_NONE, NULL, 0, NULL, syn, tip }

    static const settingrow rows[] =
    {
        ROW(G_DISPLAY, "Run timer", "Show", C_TOGGLE, "runtimer", 0, NULL, "clock stopwatch time hud", "Draws the run timer while a run is timed."),
        ROW(G_DISPLAY, "Run timer", "Size", C_STEPS, "runtimerscale", 0.05f, "%.2f", "scale big small", "The run timer's text size."),
        ROW2(G_DISPLAY, "Run timer", "Position", C_STEPS, "runtimerx", 0.01f, "%.2f", C_STEPS, "runtimery", 0.01f, "%.2f", "move place x y", "Where the timer's centre sits, as a fraction of the screen's width and height. Edit HUD moves it with the mouse."),
        ROW(G_DISPLAY, "Run timer", "Board's #1 under the timer", C_TOGGLE, "runtimerrecord", 0, NULL, "record wr best top", "While connected to the hub: the best time on this map's board, at half the timer's size under it."),
        ROW(G_DISPLAY, "Run timer", "Sub-tick time after a finish", C_TOGGLE, "runtimersubtick", 0, NULL, "tick precision", "After a flagrun or race finish, next to the time: how much faster you needed to finish to take one tick off your time."),
        ROW(G_DISPLAY, "Run timer", "Colour: before the start", C_COLOUR, "runtimeridlecolour", 0, NULL, "color idle", "The timer's colour before the run starts."),
        ROW(G_DISPLAY, "Run timer", "Colour: running", C_COLOUR, "runtimercolour", 0, NULL, "color", "The timer's colour while the run is timed."),
        ROW(G_DISPLAY, "Run timer", "Colour: new PB", C_COLOUR, "runtimerpbcolour", 0, NULL, "color finished personal best", "The timer's colour after a finish that sets a new PB."),
        ROW(G_DISPLAY, "Run timer", "Colour: faster than the ghost", C_COLOUR, "runtimerfastercolour", 0, NULL, "color finished", "The timer's colour after a finish faster than the ghost but not a PB."),
        ROW(G_DISPLAY, "Run timer", "Colour: slower", C_COLOUR, "runtimerslowercolour", 0, NULL, "color finished", "The timer's colour after a finish slower than the ghost."),
        ROW(G_DISPLAY, "Run timer", "Colour: board's #1 line", C_COLOUR, "runtimerrecordcolour", 0, NULL, "color record", "The colour of the board's #1 line under the timer."),

        ROW(G_DISPLAY, "Speedometer", "Show", C_TOGGLE, "speedometer", 0, NULL, "speed velocity ups hud", "Draws your speed in units per second."),
        ROW(G_DISPLAY, "Speedometer", "Also show 3D speed", C_TOGGLE, "speedometer3d", 0, NULL, "3d vertical falling count", "Adds a second number next to your speed that includes your vertical speed (falling and rising)."),
        ROW(G_DISPLAY, "Speedometer", "Size", C_STEPS, "speedometerscale", 0.05f, "%.2f", "scale big small", "The speedometer's text size."),
        ROW2(G_DISPLAY, "Speedometer", "Position", C_STEPS, "speedometerx", 0.01f, "%.2f", C_STEPS, "speedometery", 0.01f, "%.2f", "move place x y", "Where the speedometer's centre sits, as a fraction of the screen's width and height."),
        ROW2(G_DISPLAY, "Speedometer", "Smooth over", C_TOGGLE, "speedometersmooth", 0, NULL, C_FIELD, "speedometersmoothms", 0, "%.0f ms", "average jitter", "Shows the average speed over this many ms, so the number doesn't flicker."),
        SPECIAL(G_DISPLAY, "Speedometer", "Colour by horizontal speed", SP_BANDS, "speedometerbands", "color bands", "From each speed up, the speedometer takes that band's colour. The speed is horizontal, whatever 3D is set to."),

        ROW(G_DISPLAY, "Splits", "Show under the timer", C_TOGGLE, "splithud", 0, NULL, "checkpoint segment hud", "The last split's time and its difference to your PB's, under the run timer."),
        ROW(G_DISPLAY, "Splits", "Text size", C_STEPS, "splitscale", 0.1f, "%.1f", "scale big small", "The split lines' text size, as a multiple of the run timer's: 1.0 is the same size."),
        ROW(G_DISPLAY, "Splits", "List every split", C_TOGGLE, "splitlist", 0, NULL, "checkpoint all", "Lists every split of the run instead of the last one."),
        ROW(G_DISPLAY, "Splits", "Show split zones while playing", C_TOGGLE, "splitshowzones", 0, NULL, "checkpoint area box", "Draws the boxes that count as reaching each split."),
        ROW(G_DISPLAY, "Splits", "Fade out after the last split", C_FIELD, "splitfade", 0, "%.0f ms", "hide disappear", "How long the split lines stay after the last split before fading. 0 keeps them."),

        ROW(G_DISPLAY, "Stats panel", "Show", C_TOGGLE, "runstats", 0, NULL, "pb personal best runs hud", "Your PB, last finished run and run counts of this map's category."),
        ROW(G_DISPLAY, "Stats panel", "Size", C_STEPS, "runstatsscale", 0.05f, "%.2f", "scale big small", "The stats panel's text size."),
        ROW2(G_DISPLAY, "Stats panel", "Position", C_STEPS, "runstatsx", 0.01f, "%.3f", C_STEPS, "runstatsy", 0.01f, "%.2f", "move place x y", "Where the panel's top right corner sits, as a fraction of the screen's width and height."),

        ROW(G_DISPLAY, "Layout", "Move and resize the HUD", C_BUTTON, "sbuiclose; sleep 1 [hudedit]", 0, "edit HUD", "hudedit drag mouse move scale", "Drag the timer, speedometer, splits, stats and replay keys with the mouse; the wheel resizes."),
        ROW(G_DISPLAY, "Layout", "Speedbraten UI scale", C_STEPS, "sbuiscale", 0.1f, "%.1f", "size of these screens zoom menu big small", "Scales the speedbraten screens: settings, replays and hub."),
        ROW(G_DISPLAY, "Layout", "Scroll step", C_FIELD, "sbuiwheelstep", 0, "%.0f", "scrolling speed notch wheel mouse", "How far one wheel notch scrolls these screens."),
        ROW(G_DISPLAY, "Layout", "Scroll speed", C_FIELD, "sbuitrackpadscroll", 0, "%.0f", "scrolling touchpad trackpad smooth", "How far continuous scrolling moves these screens."),

        ROW(G_DISPLAY, "Menu background", "Image", C_PILLS, "menubackground", 0, "default chosen random", "wallpaper picture", "Default: the default background. Chosen: the picture picked below. Random: switches between your pictures."),
        SPECIAL(G_DISPLAY, "Menu background", "Pictures", SP_PICTURES, "menubackgroundfile", "wallpaper image", "Put .png or .jpg files in the backgrounds folder; open folder shows it. Clicking a picture chooses it."),
        ROW(G_DISPLAY, "Menu background", "Show the logo", C_TOGGLE, "menubackgroundlogo", 0, NULL, "", "The logo over the background."),
        ROW(G_DISPLAY, "Menu background", "Random: switch every", C_FIELD, "menubackgroundinterval", 0, "%.0f s", "interval", "With Random: how long each picture stays."),
        ROW(G_DISPLAY, "Menu background", "Random: fade", C_FIELD, "menubackgroundfade", 0, "%.0f ms", "transition", "With Random: how long switching pictures takes."),
        ROW(G_DISPLAY, "Menu background", "Dim the image", C_SLIDER, "menubackgrounddim", 0, "%.0f%%", "dark darken", "How much black is laid over the picture."),
        ROW(G_DISPLAY, "Feedback", "Menu sounds", C_TOGGLE, "uisounds", 0, NULL, "audio sfx ui click hover", "Short sounds when the cursor moves onto a control, a control is clicked or a slider is dragged."),
        ROW(G_DISPLAY, "Feedback", "Classic menu sounds", C_TOGGLE, "classicuisounds", 0, NULL, "audio sfx ui click hover classic vanilla", "Hover, click and slider sounds in the classic menus too."),
        ROW(G_DISPLAY, "Feedback", "Menu sound volume", C_SLIDER, "uisoundvol", 0, "%.0f%%", "audio sfx ui click hover loudness volume", "How loud the menu sounds play."),
        ROW(G_DISPLAY, "Feedback", "Menu animations", C_TOGGLE, "uieffects", 0, NULL, "animation effects ripple motion ui", "Controls grow under the cursor, squish when pressed, ripple when clicked and selections slide."),

        ROW(G_GHOSTS, "Your ghost", "Show the ghost of your PB", C_TOGGLE, "ghost", 0, NULL, "pb personal best", "Your PB run plays along as a see-through player."),
        ROW(G_GHOSTS, "Your ghost", "Opacity", C_SLIDER, "ghostalpha", 0, "%.2f", "transparency alpha see-through", "How solid the ghost looks."),
        ROW(G_GHOSTS, "Your ghost", "Show while the timer is stopped", C_TOGGLE, "ghostidle", 0, NULL, "idle before after finish", "Flagruns: the ghost also before the run starts and after the finish."),
        ROW(G_GHOSTS, "Your ghost", "Normal runs race the segmented PB", C_TOGGLE, "ghostsegpb", 0, NULL, "segmented", "Use this if you want to race your segmented PB rather than your normal PB."),
        SPECIAL(G_GHOSTS, "Your ghost", "On this map, race", SP_GHOSTSOURCE, NULL, "source segmented file", "Which run the ghost plays on this map."),
        SPECIAL(G_GHOSTS, "Your ghost", "Label", SP_GHOSTLABEL, NULL, "name", "The name shown over the ghost on this map."),
        ROW(G_GHOSTS, "Your ghost", "Show / hide ghosts key", C_KEYS, "toggleghosts", 0, NULL, "ghost bind", "Shows or hides your ghost and lobby ghosts together."),
        ROW(G_GHOSTS, "Time difference", "Show the time difference", C_TOGGLE, "ghostdiff", 0, NULL, "delta ahead behind", "How far ahead or behind the ghost you are, live."),
        ROW(G_GHOSTS, "Time difference", "Search its path up to", C_FIELD, "ghostdiffwindow", 0, "%.0f s", "window", "How many seconds of the ghost's path either side of its time are searched for your position."),
        ROW(G_GHOSTS, "Time difference", "Smooth over", C_FIELD, "ghostdiffsmooth", 0, "%.0f ms", "average jitter", "The shown difference is averaged over this much time."),
        ROW(G_GHOSTS, "Lobby ghosts", "Show lobby players as ghosts", C_TOGGLE, "lobbyghosts", 0, NULL, "hub multiplayer others", "Players in your hub lobby play along as ghosts."),
        ROW(G_GHOSTS, "Lobby ghosts", "Opacity", C_SLIDER, "lobbyghostalpha", 0, "%.2f", "transparency alpha see-through", "How solid lobby ghosts look."),

        ROW(G_RUNS, "All runs", "Suicide after a finish", C_TOGGLE, "finishsuicide", 0, NULL, "kill respawn restart", "Flagruns and races: a suicide once a run finishes, to start the next."),
        ROW(G_RUNS, "All runs", "Replays hold only the life of the run", C_TOGGLE, "replaylifeonly", 0, NULL, "demo recording", "A flagrun or race replay starts at the spawn of the life the run was in."),
        ROW(G_RUNS, "Flagruns", "Flagrun rules in CTF (next map)", C_TOGGLE, "flagrun", 0, NULL, "ctf capture", "CTF maps you load play as flagruns. Takes effect on the next map."),
        ROW(G_RUNS, "Flagruns", "Flag walk-back restarts the timer", C_TOGGLE, "flagrunrestart", 0, NULL, "restart reset", "Walking back onto your flag restarts the timer."),
        ROW(G_RUNS, "Flagruns", "Minimap", C_TOGGLE, "flagrunminimap", 0, NULL, "radar map", "The minimap during flagruns."),
        ROW2(G_RUNS, "Flagruns", "Set team spawn", C_KEYS, "setspawn", 0, NULL, C_BUTTON, "clearspawn", 0, "clear", "spawn point key bind", "The key saves where you stand as your spawn on this map; clear goes back to the map's spawns."),
        ROW(G_RUNS, "Flagruns", "Boards above the flags", C_TOGGLE, "flagboards", 0, NULL, "leaderboard top", "Over each flag: your PB from it, your runs and the board's top 3."),
        ROW(G_RUNS, "Flagruns", "Board text size", C_STEPS, "flagboardsize", 1, "%.0f", "scale big small", "The flag boards' text size."),
        ROW(G_RUNS, "Flagruns", "Board height above the flag", C_STEPS, "flagboardheight", 5, "%.0f", "", "How high above the flag's base the board floats."),
        ROW(G_RUNS, "Flagruns", "Boards visible within", C_STEPS, "maxparticletextdistance", 32, "%.0f", "distance far", "How far away flag boards show. This also sets how far away player names show."),
        ROW(G_RUNS, "Races", "Race rules in ffa / coop edit (next map)", C_TOGGLE, "racerules", 0, NULL, "race", "Maps with a race finish play as races. Takes effect on the next map."),
        SPECIAL(G_RUNS, "Races", "Race playerstart", SP_RACESTART, "racestart", "spawn", "Which playerstart races begin from; random picks one each time."),
        ROW2(G_RUNS, "Races", "Race playerstart window", C_KEYS, "racestarts", 0, NULL, C_BUTTON, "sbuiclose; racestarts 1", 0, "open", "spawn start pick playerstart key bind", "A side panel to choose the race playerstart, or pick one in the world with the crosshair."),
        ROW(G_RUNS, "Races", "Pick race playerstart in world", C_KEYS, "racestartpick", 0, NULL, "spawn start pick playerstart crosshair key bind", "Marks every playerstart; click the one under the crosshair. The key again cancels."),
        ROW(G_RUNS, "Races", "Downloaded maps first", C_TOGGLE, "hubmapsfirst", 0, NULL, "hub maps download", "Maps from the hub are used before your own copies of the same name."),
        ROW(G_RUNS, "Singleplayer", "Hide dead monsters", C_TOGGLE, "hidedeadmonsters", 0, NULL, "sp campaign corpses", "Dead monsters vanish at once."),
        SPECIAL(G_RUNS, "Split sets", "Split set", SP_SPLITSETS, NULL, "checkpoint", "The set of splits your runs are timed against."),
        SPECIAL(G_RUNS, "Split sets", "Name", SP_SPLITSETNAME, NULL, "checkpoint create rename delete", "Type a name, then create a new set or rename the chosen one."),
        SPECIAL(G_RUNS, "Split sets", "Splits on this map", SP_SPLITEDIT, NULL, "checkpoint edit", "Opens the split editor."),

        ROW(G_PRACTICE, "Loadout", "Health, armour, ammo, quad", C_BUTTON, "sbuiclose; loadout 1", 0, "open", "loadout ammo health armour quad invincible god insta effic", "A side panel to give yourself any health, armour, ammo and quad for practice. Runs using it don't count."),
        ROW(G_PRACTICE, "Movement", "Auto jump", C_TOGGLE, "practiceautojump", 0, NULL, "bhop hold space jump", "Holding jump jumps again as soon as you land. Runs using it don't count."),
        ROW(G_PRACTICE, "Movement", "Forward boost", C_TOGGLE, "practiceboostforward", 0, NULL, "kickback shotgun rifle chaingun pistol boost", "Shotgun, chaingun, rifle and pistol push you where you aim. Runs using it don't count."),
        ROW(G_PRACTICE, "Visualizers", "Practice visualizers", C_TOGGLE, "practicevisualizers", 0, NULL, "practice helpers show", "Turns on everything ticked below. Not saved: every launch starts with it off."),
        ROW(G_PRACTICE, "Visualizers", "Visualizers on / off key", C_KEYS, "togglevisualizers", 0, NULL, "practice visualizers helpers bind", "Turns the practice visualizers on or off."),
        ROW(G_PRACTICE, "Map materials", "Clip", C_TOGGLE, "practiceclip", 0, NULL, "material", "Shows clip material (invisible walls that block players) outside edit mode."),
        ROW(G_PRACTICE, "Map materials", "Noclip", C_TOGGLE, "practicenoclip", 0, NULL, "material", "Shows noclip material (geometry you pass through) outside edit mode."),
        ROW(G_PRACTICE, "Map materials", "Death", C_TOGGLE, "practicedeath", 0, NULL, "material kill", "Shows death material (kills you on touch) outside edit mode."),
        ROW(G_PRACTICE, "Map materials", "Game clip", C_TOGGLE, "practicegameclip", 0, NULL, "material", "Shows gameclip material outside edit mode."),
        ROW(G_PRACTICE, "Map objects", "Jumppads", C_TOGGLE, "practicejumppads", 0, NULL, "pad", "Draws each jumppad's trigger area and the way it pushes you."),
        ROW(G_PRACTICE, "Map objects", "Teleports", C_TOGGLE, "practiceteleports", 0, NULL, "teleporter", "Draws each teleport's trigger area and where it sends you."),
        ROW(G_PRACTICE, "Map objects", "Spawn points", C_TOGGLE, "practicespawns", 0, NULL, "start", "Draws a player-sized box at each player start, where spawning puts you."),
        ROW(G_PRACTICE, "Map objects", "Flagrun flags", C_TOGGLE, "practiceflags", 0, NULL, "ctf", "Draws the area your feet must enter to take or score each flag."),
        ROW(G_PRACTICE, "Map objects", "Race finishes", C_TOGGLE, "practiceracefinish", 0, NULL, "end", "Draws each race finish where your body has to reach it (one eye height below the finish cube)."),
        ROW(G_PRACTICE, "Map objects", "Campaign finishes", C_TOGGLE, "practicecampaignfinish", 0, NULL, "sp end", "Draws the triggers that end or change a campaign map."),
        ROW(G_PRACTICE, "Map objects", "Campaign triggers", C_TOGGLE, "practicetriggers", 0, NULL, "sp", "Draws the other level triggers of campaign maps."),
        ROW(G_PRACTICE, "Monsters", "Monster groups", C_TOGGLE, "practicegroups", 0, NULL, "tag", "Shows which group (tag) each monster belongs to."),
        ROW(G_PRACTICE, "Monsters", "Monster health", C_TOGGLE, "practicehealth", 0, NULL, "hp damage", "Shows how much health damaged monsters have left."),
        ROW(G_PRACTICE, "Monsters", "Explosive health", C_TOGGLE, "practicebarrels", 0, NULL, "barrel hp", "Shows how much health each barrel has left."),
        ROW2(G_PRACTICE, "Monsters", "Through walls, within", C_TOGGLE, "practicexray", 0, NULL, C_FIELD, "practicexrayradius", 0, "%.0f", "xray wallhack", "Draws living monsters' boxes through walls, up to this far away. 0: the whole map."),
        ROW(G_PRACTICE, "Projectiles", "Rocket and grenade paths", C_TOGGLE, "practiceprojectiles", 0, NULL, "rocket grenade trajectory explosion path", "With the rocket or grenade launcher: where a shot would fly and explode. Your shots in flight keep theirs."),
        ROW(G_PRACTICE, "Projectiles", "Blast radius", C_TOGGLE, "practiceprojectileradius", 0, NULL, "rocket grenade explosion splash", "Draws how far each explosion reaches around its point."),
        ROW2(G_PRACTICE, "Bounce edges", "Bounce edges, within", C_TOGGLE, "practicebounceedges", 0, NULL, C_FIELD, "practicebounceradius", 0, "%.0f", "gravity edge", "Highlights top edges that clear your built-up fall speed when you rise past them, up to this far away. 0: the whole map."),
        ROW(G_PRACTICE, "Bounce edges", "Shallow approaches", C_TOGGLE, "practicebounceshallow", 0, NULL, "", "For the edge you look at: draws the approaches that slide you up its side."),
        ROW(G_PRACTICE, "Bounce edges", "Head on", C_TOGGLE, "practicebounceheadon", 0, NULL, "takeoff", "For the edge you look at: draws where a head-on takeoff works."),
        ROW(G_PRACTICE, "Bounce edges", "For speed", C_FIELD, "practicebouncespeed", 0, "%.0f u/s", "velocity", "The horizontal speed the approaches and zones are worked out for."),
        SPECIAL(G_PRACTICE, "Bounce edges", "Looked-at edge", SP_BOUNCEFREEZE, NULL, "freeze", "Freezing keeps showing the edge you look at now."),
        ROW(G_PRACTICE, "Bounce edges", "Freeze bounce edge", C_KEYS, "practicebouncefreeze", 0, NULL, "freeze bind", "Freezes the edge you look at, or lets it follow your view again."),
        ROW(G_PRACTICE, "Bounce edges", "Last jump", C_TOGGLE, "practicelastjump", 0, NULL, "", "Marks where your last jump left the ground."),
        ROW(G_PRACTICE, "Bounce edges", "Last bump", C_TOGGLE, "practicelastbump", 0, NULL, "", "Shows what your last bump on an edge did, on the HUD for a few seconds."),
        ROW(G_PRACTICE, "Stuck spots", "Stuck exits", C_TOGGLE, "practicestuckexits", 0, NULL, "", "While you're wedged in a wall building fall speed: where letting go of the keys throws you, and whether that clips you through the map geometry."),
        ROW(G_PRACTICE, "Stuck spots", "Stuck spots", C_TOGGLE, "practicestuckspots", 0, NULL, "", "Spots where holding W wedges you in the map geometry, building fall speed in the air; green where letting go clips you through. Found with find on this map, and saved per map."),
        SPECIAL(G_PRACTICE, "Stuck spots", "Stuck spots on this map", SP_STUCKSCAN, NULL, "find scan", "Searches the whole map for stuck spots."),
        ROW(G_PRACTICE, "Save states", "Save state", C_KEYS, "savestate", 0, NULL, "savestate bind", "Saves where you are and how you move."),
        ROW(G_PRACTICE, "Save states", "Load saved state", C_KEYS, "loadstate", 0, NULL, "loadstate bind", "Goes back to the saved state."),
        ROW(G_PRACTICE, "Save states", "Step back", C_KEYS, "loadautostate", 0, NULL, "auto state undo bind", "Goes back to the last auto state."),
        ROW(G_PRACTICE, "Save states", "Savestate menu", C_KEYS, "savestates", 0, NULL, "savestates named menu bind", "Opens the menu of named save states."),
        ROW(G_PRACTICE, "Save states", "Auto state every", C_FIELD, "autostateinterval", 0, "%.0f ms", "save state savestate", "A state is saved this often; step back loads the last one. 0: never."),
        ROW(G_PRACTICE, "Save states", "Auto states kept", C_FIELD, "autostatecount", 0, "%.0f", "save state savestate", "How many auto states step back can go through."),
        ROW(G_PRACTICE, "Save states", "Wait after load", C_FIELD, "loadstatedelay", 0, "%.0f ms", "freeze pause savestate", "After loading a state, you stand still this long before it plays on."),

        ROW(G_CONTROLS, "Movement", "Hold keys through respawn", C_TOGGLE, "bufferkeys", 0, NULL, "buffer input", "Movement keys held through a respawn keep moving the new life from its first tick."),
        ROW(G_CONTROLS, "Restart and respawn", "Restart run", C_KEYS, "speedrunreset", 0, NULL, "reset restart bind", "Restarts the run from its first map."),
        ROW(G_CONTROLS, "Restart and respawn", "After standing still for", C_FIELD, "speedrunresetidle", 0, "%.0f ms", "reset idle", "The restart waits until you give no movement or attack input this long; input before that cancels it."),
        ROW(G_CONTROLS, "Restart and respawn", "Instant reset", C_TOGGLE, "speedruninstantreset", 0, NULL, "reset", "Restarts without loading the map again when it can. Off: every reset loads the map."),
        ROW(G_CONTROLS, "Restart and respawn", "Loading screen for", C_FIELD, "speedrunresetload", 0, "%.0f ms", "reset", "A short loading screen on an instant reset, so you can already press keys for the run's start: keys pressed meanwhile are held on its first tick. 0: no loading screen."),
        ROW(G_CONTROLS, "Restart and respawn", "Suicide + respawn", C_KEYS, "speedrunrespawn", 0, NULL, "kill bind", "Suicides and respawns at once."),
        ROW(G_CONTROLS, "Restart and respawn", "Race playerstart window", C_KEYS, "racestarts", 0, NULL, "spawn start pick playerstart key bind", "Opens or closes the race playerstart window."),
        ROW(G_CONTROLS, "Restart and respawn", "Pick race playerstart in world", C_KEYS, "racestartpick", 0, NULL, "spawn start pick playerstart crosshair key bind", "Marks every playerstart; click the one under the crosshair. The key again cancels."),
        ROW2(G_CONTROLS, "Restart and respawn", "Set team spawn", C_KEYS, "setspawn", 0, NULL, C_BUTTON, "clearspawn", 0, "clear", "spawn point key bind flagrun", "The key saves where you stand as your team's spawn; clear forgets it."),
        ROW(G_CONTROLS, "Save state keys", "Save state", C_KEYS, "savestate", 0, NULL, "savestate bind", "Saves where you are and how you move."),
        ROW(G_CONTROLS, "Save state keys", "Load saved state", C_KEYS, "loadstate", 0, NULL, "loadstate bind", "Goes back to the saved state."),
        ROW(G_CONTROLS, "Save state keys", "Step back", C_KEYS, "loadautostate", 0, NULL, "auto state undo bind", "Goes back to the last auto state."),
        ROW(G_CONTROLS, "Save state keys", "Savestate menu", C_KEYS, "savestates", 0, NULL, "savestates named menu bind", "Opens the menu of named save states."),
        ROW(G_CONTROLS, "Ghost and practice keys", "Show / hide ghosts", C_KEYS, "toggleghosts", 0, NULL, "ghost bind", "Shows or hides your ghost and lobby ghosts together."),
        ROW(G_CONTROLS, "Ghost and practice keys", "Visualizers on / off", C_KEYS, "togglevisualizers", 0, NULL, "practice visualizers helpers bind", "Turns the practice visualizers on or off."),
        ROW(G_CONTROLS, "Ghost and practice keys", "Freeze bounce edge", C_KEYS, "practicebouncefreeze", 0, NULL, "bounce freeze bind", "Freezes the bounce edge you look at, or lets it follow your view again."),
        ROW(G_CONTROLS, "Screen keys", "Settings", C_KEYS, "settings", 0, NULL, "options menu bind", "Opens and closes this screen."),
        ROW(G_CONTROLS, "Screen keys", "Hub view", C_KEYS, "hubview", 0, NULL, "online players bind", "Opens and closes the hub view."),
        ROW(G_CONTROLS, "Screen keys", "Replays", C_KEYS, "replays", 0, NULL, "demo browser bind", "Opens and closes the replays screen."),
        ROW(G_CONTROLS, "Screen keys", "Recent maps", C_KEYS, "recent", 0, NULL, "maps played history bind", "Opens and closes your recently played maps."),
        ROW(G_CONTROLS, "Screen keys", "Board", C_KEYS, "board", 0, NULL, "leaderboard records map page bind", "Opens and closes the current map's board."),
        ROW(G_CONTROLS, "Screen keys", "Split editor", C_KEYS, "splitedit", 0, NULL, "splits zones bind", "Shows and hides the split editor panel."),
        ROW(G_CONTROLS, "Screen keys", "HUD editor", C_KEYS, "hudedit", 0, NULL, "hud layout move bind", "Opens and closes the HUD editor."),

        ROW(G_REPLAYS, "Saving", "Save replays automatically", C_TOGGLE, "replayautosave", 0, NULL, "demo record", "Every run is saved as a replay."),
        ROW(G_REPLAYS, "Saving", "Keep PB replays", C_TOGGLE, "replaykeeppb", 0, NULL, "pb personal best protect", "A replay that sets a new PB is marked keep, so cleanup never deletes it."),
        ROW(G_REPLAYS, "Saving", "Unfinished replays kept", C_FIELD, "replaymaxunfinished", 0, "%.0f", "demo dnf delete", "The oldest unfinished replays beyond this many are deleted."),
        ROW(G_REPLAYS, "Saving", "Cleanup rules", C_BUTTON, "cleanup", 0, "edit rules..", "demo delete clean", "Rules that delete old replays."),
        ROW(G_REPLAYS, "Watching", "Show the time", C_TOGGLE, "replayviewhud", 0, NULL, "demo timer", "The replay's time while watching."),
        ROW(G_REPLAYS, "Watching", "Show the replay keys under it", C_TOGGLE, "replayviewkeys", 0, NULL, "demo controls help", "The line of keys that control the replay."),
        ROW(G_REPLAYS, "Watching", "Show the keys and mouse", C_TOGGLE, "replayinputs", 0, NULL, "demo inputs", "The player's keys and mouse while watching."),
        ROW(G_REPLAYS, "Watching", "Keys and mouse size", C_STEPS, "replayinputscale", 0.05f, "%.2f", "inputs scale", "The keys and mouse display's size."),
        ROW2(G_REPLAYS, "Watching", "Keys and mouse position", C_STEPS, "replayinputx", 0.01f, "%.2f", C_STEPS, "replayinputy", 0.01f, "%.2f", "inputs move x y", "Where the keys and mouse display sits, as a fraction of the screen's width and height."),
        ROW(G_REPLAYS, "Watching", "Fast-forward speed", C_STEPS, "replayfastspeed", 1, "%.0fx", "demo speed f", "How fast the replay runs while F is held."),
        ROW(G_REPLAYS, "Watching", "Seek step", C_STEPS, "replayseekstep", 1, "%.0f s", "demo skip jump arrow", "How far one seek jumps."),
        ROW(G_REPLAYS, "Video render", "Size", C_PILLS, "replayrendersize", 0, "window 720p 1080p 1440p 4K custom", "video resolution export", "The rendered video's size."),
        SPECIAL(G_REPLAYS, "Video render", "Custom size", SP_RENDERCUSTOM, NULL, "video resolution width height", "Width and height of a custom size."),
        SPECIAL(G_REPLAYS, "Video render", "ffmpeg", SP_FFMPEG, "movieffmpegpath", "video encoder mp4 h264 path", "The ffmpeg that encodes videos as MP4. It is looked for on its own; choose one if it isn't found. Video render needs it."),
        ROW(G_REPLAYS, "Video render", "FPS", C_PILLVALS, "replayrenderfps", 0, "30 60 120", "video framerate frames", "Frames per second of the video."),
        ROW(G_REPLAYS, "Video render", "Tail after the finish", C_FIELD, "replayrendertail", 0, "%.0f s", "video end", "How long the video goes on after the run ends."),
        ROW(G_REPLAYS, "Video render", "Show inputs", C_TOGGLE, "replayrenderinputs", 0, NULL, "video keys mouse", "The keys and mouse in the video."),
        ROW(G_REPLAYS, "Video render", "Show the replay bar", C_TOGGLE, "replayrenderbar", 0, NULL, "video progress", "The replay's progress bar in the video."),
        ROW(G_REPLAYS, "Video render", "Show ghosts", C_TOGGLE, "replayrenderghosts", 0, NULL, "video", "Ghosts in the video."),
        ROW(G_REPLAYS, "Video render", "Run info at the finish", C_TOGGLE, "replayrenderinfo", 0, NULL, "video", "The run's details at the finish."),
        ROW(G_REPLAYS, "Video render", "Full console at the finish", C_TOGGLE, "replayrenderconsole", 0, NULL, "video chat", "The whole console at the finish."),

        SPECIAL(G_ONLINE, "Hub", "Status", SP_HUBSTATUS, NULL, "connection online lobby", "The hub connection, your name on it and your lobby."),
        ROW(G_ONLINE, "Hub", "Address", C_TEXT, "hubhost", 0, NULL, "server host ip", "The hub's address."),
        ROW(G_ONLINE, "Hub", "Port", C_FIELD, "hubport", 0, "%.0f", "server", "The hub's port."),
        ROW(G_ONLINE, "Hub", "Do not disturb", C_TOGGLE, "donotdisturb", 0, NULL, "dnd quiet chat", "Others' chat and comings and goings go to the full console only; no lobby ghosts or record sound. Not saved."),
        ROW(G_ONLINE, "Hub", "Show chat in the hub view", C_TOGGLE, "hubviewchat", 0, NULL, "messages", "The chat panel under the hub view's players."),
        ROW(G_ONLINE, "Hub", "Hub view key", C_KEYS, "hubview", 0, NULL, "online players bind", "Opens and closes the hub view."),
        ROW(G_ONLINE, "Hub", "Hub key", C_BUTTON, "hubforgetkey", 0, "ask again", "key trust", "Asks the hub for its key again."),
        ROW(G_ONLINE, "Servers", "Choose maps with #forcemap", C_TOGGLE, "serverforcemap", 0, NULL, "speedyruns map play server", "On a race server, play on a race map's page sends #forcemap."),
        ROW(G_ONLINE, "Servers", "Get the map after editing", C_TOGGLE, "servereditgetmap", 0, NULL, "getmap edit mode speedyruns server", "On a race server, leaving edit mode gets the server's map again. Off: your edits stay, but the server stops counting your runs until you /getmap."),
        SPECIAL(G_ONLINE, "Witness", "Status", SP_WITNESSSTATUS, NULL, "connection verify", "The witness connection and its keys."),
        ROW(G_ONLINE, "Witness", "Address", C_TEXT, "witnesshost", 0, NULL, "server host ip", "The witness's address. Empty: the one the hub names."),
        ROW(G_ONLINE, "Witness", "Port", C_FIELD, "witnessport", 0, "%.0f", "server", "The witness's port."),
        ROW(G_ONLINE, "Witness", "Witness keys", C_BUTTON, "witnessforgetkeys", 0, "ask again", "key trust", "Asks the witness for its keys again."),
    };
    static const int NUMROWS = sizeof(rows)/sizeof(rows[0]);

#undef ROW
#undef ROW2
#undef SPECIAL

    // query word -> words it also searches for
    static const char * const synonyms[][2] =
    {
        { "clock", "timer stopwatch" }, { "stopwatch", "timer" },
        { "color", "colour" }, { "transparency", "opacity" }, { "alpha", "opacity" }, { "transparent", "opacity" },
        { "speed", "speedometer" }, { "velocity", "speedometer speed" }, { "ups", "speedometer" },
        { "keybind", "key keys" }, { "bind", "key keys" }, { "hotkey", "key keys" }, { "shortcut", "key keys" },
        { "reset", "restart" }, { "respawn", "suicide" }, { "checkpoint", "split splits" }, { "segment", "split splits" },
        { "record", "board" }, { "wr", "board record" }, { "leaderboard", "board boards" },
        { "demo", "replay replays" }, { "recording", "replay render" }, { "video", "render" }, { "export", "render" },
        { "wallpaper", "background" }, { "lobby", "hub" }, { "online", "hub witness" }, { "server", "hub witness" },
        { "scale", "size" }, { "zoom", "size" }, { "chat", "hub" }, { "savestate", "state" }, { "hud", "display" },
    };

    static string query = "";
    static int curgroup = G_DISPLAY;
    static char *defaults[NUMROWS][2];
    static int pictures = -1, picturepage = 0;
    static string splitsetname = "", ghostlabelbuf = "";
    static int drawcount = 0;

    // reads and writes vars by name, so a missing one (another base) just hides its row

    static ident *varident(const char *name)
    {
        if(!name) return NULL;
        ident *id = getident(name);
        return id && (id->type == ID_VAR || id->type == ID_FVAR || id->type == ID_SVAR) ? id : NULL;
    }

    static float varvalue(ident *id) { return id->type == ID_VAR ? float(*id->storage.i) : (id->type == ID_FVAR ? *id->storage.f : 0); }
    static float varlo(ident *id) { return id->type == ID_VAR ? float(id->minval) : id->minvalf; }
    static float varhi(ident *id) { return id->type == ID_VAR ? float(id->maxval) : id->maxvalf; }

    static void setvalue(ident *id, float v)
    {
        if(id->type == ID_VAR) setvar(id->name, int(roundf(v)));
        else if(id->type == ID_FVAR) setfvar(id->name, v);
    }

    static void varstring(ident *id, char *out, int len)
    {
        switch(id->type)
        {
            case ID_VAR:
                if(id->flags & IDF_HEX) nformatstring(out, len, "0x%06X", *id->storage.i);
                else nformatstring(out, len, "%d", *id->storage.i);
                break;
            case ID_FVAR: nformatstring(out, len, "%g", *id->storage.f); break;
            case ID_SVAR: copystring(out, *id->storage.s, len); break;
        }
    }

    static void setvarstring(ident *id, const char *s)
    {
        switch(id->type)
        {
            case ID_VAR: setvar(id->name, int(strtol(s, NULL, 0))); break;
            case ID_FVAR: setfvar(id->name, float(atof(s))); break;
            case ID_SVAR: setsvar(id->name, s); break;
        }
    }

    // what every row held when the screens were opened, for undo
    static char *opened[NUMROWS][2];

    // a variable the settings screen shows as a setting
    bool settingsrowvar(const char *name)
    {
        loopi(NUMROWS)
        {
            const settingrow &r = rows[i];
            if(r.type1 != C_KEYS && r.type1 != C_BUTTON && r.type1 != C_SPECIAL && r.name1 && !strcmp(r.name1, name)) return true;
            if(r.type2 && r.type2 != C_KEYS && r.type2 != C_BUTTON && r.name2 && !strcmp(r.name2, name)) return true;
        }
        return false;
    }

    // "section: label" of the row that sets var, else NULL; toggle: the row is an on/off switch
    const char *settingsrowlabel(const char *var, bool &toggle)
    {
        static string buf;
        loopi(NUMROWS)
        {
            const settingrow &r = rows[i];
            bool first = r.type1 != C_KEYS && r.type1 != C_BUTTON && r.type1 != C_SPECIAL && r.name1 && !strcmp(r.name1, var),
                 second = !first && r.type2 && r.type2 != C_KEYS && r.type2 != C_BUTTON && r.name2 && !strcmp(r.name2, var);
            if(!first && !second) continue;
            toggle = (first ? r.type1 : r.type2) == C_TOGGLE;
            formatstring(buf, "%s: %s", r.section, r.label);
            return buf;
        }
        return NULL;
    }

    // the label of the key row binding action, else NULL
    const char *settingsbindlabel(const char *action)
    {
        loopi(NUMROWS) if(rows[i].type1 == C_KEYS && !strcmp(rows[i].name1, action)) return rows[i].label;
        return NULL;
    }

    static bool rowedited(int r)
    {
        const char *names[2] = { rows[r].name1, rows[r].name2 };
        loopi(2)
        {
            ident *id = varident(names[i]);
            if(!id || !opened[r][i]) continue;
            string cur;
            varstring(id, cur, sizeof(cur));
            if(strcmp(cur, opened[r][i])) return true;
        }
        return false;
    }

    static void undorow(int r)
    {
        const char *names[2] = { rows[r].name1, rows[r].name2 };
        loopi(2)
        {
            ident *id = varident(names[i]);
            if(id && opened[r][i]) setvarstring(id, opened[r][i]);
        }
    }

    static void snapshot(char *(&to)[NUMROWS][2])
    {
        loopi(NUMROWS)
        {
            const char *names[2] = { rows[i].name1, rows[i].name2 };
            loopj(2)
            {
                DELETEA(to[i][j]);
                ident *id = rows[i].type1 == C_KEYS && !j ? NULL : varident(names[j]);
                if(!id) continue;
                string s;
                varstring(id, s, sizeof(s));
                to[i][j] = newstring(s);
            }
        }
    }
    // run from speedbraten.cfg, which runs before the saved config: what every row holds then is its default
    ICOMMAND(sbsettingsdefaults, "", (), snapshot(defaults));

    static int csint(const char *cmd) { return execute(cmd); }

    static void csstr(const char *cmd, char *out, int len)
    {
        char *s = executestr(cmd);
        copystring(out, s ? s : "", len);
        delete[] s;
    }

    static const char *svar(const char *name)
    {
        ident *id = varident(name);
        return id && id->type == ID_SVAR ? *id->storage.s : "";
    }

    // a download of an ffmpeg build with an H.264 encoder: a zip on Windows and macOS; Linux
    // distributions package their own, which ffmpeg.org's page points to
    const char *ffmpegurl()
    {
#if defined(WIN32)
        return "https://www.gyan.dev/ffmpeg/builds/ffmpeg-release-essentials.zip";
#elif defined(__APPLE__) && (defined(__arm64__) || defined(__aarch64__))
        return "https://ffmpeg.martin-riedl.de/download/macos/arm64/1795207104_9.1/ffmpeg.zip";
#elif defined(__APPLE__)
        return "https://ffmpeg.martin-riedl.de/redirect/latest/macos/amd64/release/ffmpeg.zip";
#else
        return "https://ffmpeg.org/download.html#build-linux";
#endif
    }

    // the ffmpeg picker, shared by the settings row and the render panel. ffmpegpicking takes a
    // finished pick, refusing one that isn't a working ffmpeg, and says whether the dialog is open
    bool ffmpegpicking()
    {
        int state;
        {
            sbui::toastscope t(sbui::TOAST_ERRORS);
            state = csint("ospickstate");
        }
        if(state == 2)
        {
            string picked, before, found;
            csstr("ospickresult", picked, sizeof(picked));
            copystring(before, svar("movieffmpegpath"));
            setsvar("movieffmpegpath", picked);
            csstr("movieffmpegfound", found, sizeof(found));
            if(strcmp(found, picked))
            {
                setsvar("movieffmpegpath", before);
                const char *name = max(strrchr(picked, '/'), strrchr(picked, '\\'));
                defformatstring(msg, "%s isn't a working ffmpeg", name ? name + 1 : picked);
                sbui::toast(msg, 2);
            }
        }
        return state == 1;
    }

    // opens the file dialog in the folder of the ffmpeg in use
    void ffmpegpick()
    {
        string dir;
        csstr("movieffmpegfound", dir, sizeof(dir));
        char *slash = strrchr(dir, '/'), *bslash = strrchr(dir, '\\');
        if(bslash > slash) slash = bslash;
        if(slash) *slash = '\0'; else dir[0] = '\0';
        defformatstring(cmd, "ospickfile [Choose ffmpeg] %s [ffmpeg.exe]", escapestring(dir));
        sbui::run(cmd);
    }

    // the ffmpeg in use (or "not found"), right-aligned between left and right on the line at cy, with
    // the buttons to choose one, go back to looking for it on its own and, while none is found, get one
    void drawffmpegpath(float left, float right, float cy, float cs, float ch, bool getbutton)
    {
        string found;
        bool choosing = ffmpegpicking();
        csstr("movieffmpegfound", found, sizeof(found));
        const char *label = choosing ? "choosing.." : "choose..";
        float bw = sbui::textwidth(label, cs) + pt(28), x = right - bw;
        if(sbui::button(box(x, cy - ch/2, bw, ch), label, cs, 0x2A3142, 0xF2F4F8, 0x3A4459) && !choosing) ffmpegpick();
        if(getbutton && !found[0])
        {
            float gw = sbui::textwidth("get ffmpeg", cs) + pt(28);
            x -= gw + pt(8);
            if(sbui::button(box(x, cy - ch/2, gw, ch), "get ffmpeg", cs, 0x2A3142, 0xF2F4F8, 0x3A4459)) osopenurl(ffmpegurl());
        }
        if(svar("movieffmpegpath")[0])
        {
            float rw = sbui::textwidth("auto", cs) + pt(28);
            x -= rw + pt(8);
            if(sbui::button(box(x, cy - ch/2, rw, ch), "auto", cs, 0x2A3142, 0xF2F4F8, 0x3A4459)) setsvar("movieffmpegpath", "");
        }
        // the found path, cut from the left to fit
        float room = x - pt(12) - left;
        if(found[0] && !strchr(found, '/') && !strchr(found, '\\')) concatstring(found, " (on PATH)");
        const char *shown = found[0] ? found : "not found";
        while(*shown && sbui::textwidth(shown, cs) > room) shown++;
        string text;
        formatstring(text, "%s%s", shown != found && found[0] ? ".." : "", shown);
        sbui::text(text, x - pt(12) - sbui::textwidth(text, cs), cy - cs/2, cs, found[0] ? 0xF2F4F8 : 0xE05A7A);
    }

    static bool hascommand(const char *name) { ident *id = getident(name); return id && id->type == ID_COMMAND; }

    static bool rowvisible(int r)
    {
        const settingrow &row = rows[r];
        switch(row.type1)
        {
            case C_TOGGLE: case C_STEPS: case C_FIELD: case C_SLIDER: case C_PILLS: case C_PILLVALS: case C_COLOUR: case C_TEXT:
                if(!varident(row.name1)) return false;
                break;
            case C_KEYS:
                if(!identexists(row.name1)) return false;
                break;
            case C_SPECIAL:
                switch(int(row.step1))
                {
                    case SP_GHOSTSOURCE: case SP_GHOSTLABEL:
                    {
                        if(!hascommand("ghostchoice")) return false;
                        string src;
                        csstr("ghostchoice source", src, sizeof(src));
                        return src[0] != '\0';
                    }
                    case SP_RENDERCUSTOM: return getvar("replayrendersize") == 5;
                    case SP_FFMPEG: return hascommand("movieffmpegfound") && hascommand("ospickfile");
                    case SP_BOUNCEFREEZE: return hascommand("practicebouncefreeze");
                    case SP_STUCKSCAN: return hascommand("practicestuckmapscan");
                    case SP_RACESTART: return varident("racestart") != NULL;
                    case SP_BANDS: return hascommand("speedometerbandcount");
                }
                break;
        }
        return true;
    }

    // search

    static void addwords(vector<char *> &words, const char *s)
    {
        if(!s) return;
        string w;
        int n = 0;
        for(const char *p = s;; p++)
        {
            if(*p && (isalnum(uchar(*p)) || *p == '#'))
            {
                if(n < MAXSTRLEN - 1) w[n++] = cubelower(*p);
                continue;
            }
            if(n) { w[n] = '\0'; words.add(newstring(w)); n = 0; }
            if(!*p) break;
        }
    }

    static vector<char *> rowwords[NUMROWS];

    static vector<char *> &wordsof(int r)
    {
        vector<char *> &w = rowwords[r];
        if(w.empty())
        {
            const settingrow &row = rows[r];
            addwords(w, row.label);
            addwords(w, row.section);
            addwords(w, groupnames[row.group]);
            addwords(w, row.synonyms);
            if(row.type1 != C_BUTTON) addwords(w, row.name1);
            if(row.type2 != C_BUTTON) addwords(w, row.name2);
        }
        return w;
    }

    // a and b differ by at most one insertion, deletion, substitution or swap of neighbours
    static bool within1(const char *a, int la, const char *b, int lb)
    {
        if(abs(la - lb) > 1) return false;
        int i = 0;
        while(i < la && i < lb && a[i] == b[i]) i++;
        if(i == la && i == lb) return true;
        if(la == lb)
        {
            if(!strncmp(a + i + 1, b + i + 1, la - i - 1)) return true;
            return i + 1 < la && a[i] == b[i+1] && a[i+1] == b[i] && !strncmp(a + i + 2, b + i + 2, la - i - 2);
        }
        if(la > lb) return !strncmp(a + i + 1, b + i, lb - i);
        return !strncmp(a + i, b + i + 1, la - i);
    }

    // term is the start of word, allowing one typo in terms of four letters or more
    static bool wordmatch(const char *term, const char *word)
    {
        int lt = strlen(term), lw = strlen(word);
        if(lt <= lw && !strncmp(term, word, lt)) return true;
        if(lt < 4) return false;
        for(int l = lt - 1; l <= lt + 1; l++) if(l >= 1 && l <= lw && within1(term, lt, word, l)) return true;
        return false;
    }

    struct searchterm { vector<char *> forms; };
    static vector<searchterm> terms;
    static vector<char *> alsoterms; // synonyms the query brought in, to say so
    static string parsedquery = "\x01";

    static void parsequery()
    {
        if(!strcmp(parsedquery, query)) return;
        copystring(parsedquery, query);
        loopv(terms) terms[i].forms.deletearrays();
        terms.setsize(0);
        alsoterms.deletearrays();
        vector<char *> words;
        addwords(words, query);
        loopv(words)
        {
            searchterm &t = terms.add();
            t.forms.add(newstring(words[i]));
            int len = strlen(words[i]);
            loopj(sizeof(synonyms)/sizeof(synonyms[0]))
            {
                const char *key = synonyms[j][0];
                if(strcmp(key, words[i]) && (len < 4 || strncmp(key, words[i], len))) continue;
                vector<char *> extra;
                addwords(extra, synonyms[j][1]);
                loopvk(extra)
                {
                    t.forms.add(newstring(extra[k]));
                    bool seen = false;
                    loopvj(alsoterms) if(!strcmp(alsoterms[j], extra[k])) seen = true;
                    if(!seen) alsoterms.add(newstring(extra[k]));
                }
                extra.deletearrays();
            }
        }
        words.deletearrays();
    }

    static bool termmatches(const searchterm &t, const char *word)
    {
        loopv(t.forms) if(wordmatch(t.forms[i], word)) return true;
        return false;
    }

    static bool rowmatches(int r)
    {
        if(terms.empty()) return true;
        vector<char *> &w = wordsof(r);
        loopv(terms)
        {
            bool any = false;
            loopvj(w) if(termmatches(terms[i], w[j])) { any = true; break; }
            if(!any) return false;
        }
        return true;
    }

    static bool wordhighlighted(const char *word)
    {
        loopv(terms) if(termmatches(terms[i], word)) return true;
        return false;
    }

    // a label with the words the search matched marked behind them
    static void drawlabel(const char *s, float x, float y, float size, int colour, float maxwidth)
    {
        if(terms.length() && sbui::textwidth(s, size) <= maxwidth)
        {
            string w;
            for(const char *p = s; *p;)
            {
                while(*p && !(isalnum(uchar(*p)) || *p == '#')) p++;
                const char *start = p;
                int n = 0;
                while(*p && (isalnum(uchar(*p)) || *p == '#')) { if(n < MAXSTRLEN - 1) w[n++] = cubelower(*p); p++; }
                if(!n) break;
                w[n] = '\0';
                if(!wordhighlighted(w)) continue;
                string before, word;
                copystring(before, s, start - s + 1);
                copystring(word, start, p - start + 1);
                float bx = x + sbui::textwidth(before, size), bw = sbui::textwidth(word, size);
                sbui::fill(box(bx - pt(3), y - pt(2), bw + pt(6), size + pt(4)), 0xE05A7A, 90, pt(4));
            }
        }
        sbui::text(s, x, y, size, colour, 255, maxwidth);
    }

    // colour picker

    static struct
    {
        bool open;
        int row, band, frame;
        float r, g, b;
        string hex, label;
        box at;
    } picker = { false, -1, -1, 0, 0, 0, 0, "", "", box() };

    static int pickercolour() { return (int(picker.r) << 16) | (int(picker.g) << 8) | int(picker.b); }

    static void applypicker()
    {
        int col = pickercolour();
        if(picker.band >= 0)
        {
            defformatstring(speedcmd, "speedometerband %d speed", picker.band);
            defformatstring(cmd, "speedometerbandset %d %d %06X", picker.band, csint(speedcmd), col);
            sbui::run(cmd);
        }
        else if(rows[picker.row].name1) setvar(rows[picker.row].name1, col);
    }

    static void openpicker(int row, int band, int colour, const char *label, float x, float y)
    {
        picker.open = true;
        picker.row = row;
        picker.band = band;
        picker.frame = drawcount;
        picker.r = (colour >> 16) & 0xFF;
        picker.g = (colour >> 8) & 0xFF;
        picker.b = colour & 0xFF;
        formatstring(picker.hex, "%06X", colour);
        copystring(picker.label, label);
        picker.at = box(x, y, 0, 0);
    }

    static const int presetcolours[] = { 0xFFFFFF, 0x808080, 0x40FF80, 0xFFFF40, 0xFF8040, 0xFF4040, 0xFF40FF, 0x40A0FF };

    static void drawpicker(float w, float h)
    {
        float pw = pt(380), pad = pt(16), ph = pt(330);
        box all(clamp(picker.at.x - pw, pt(8), w - pw - pt(8)), clamp(picker.at.y, pt(8), h - ph - pt(8)), pw, ph);
        sbui::fill(box(all.x + pt(5), all.y + pt(6), pw, ph), 0x000000, 120, pt(12));
        sbui::fill(all, 0x232A3A, 255, pt(12));
        sbui::outline(all, max(pt(1), 1.0f), 0x5A6680, 255, pt(12));
        float x = all.x + pad, y = all.y + pad;
        sbui::text(picker.label, x, y, pt(20), 0xFFFFFF, 255, pw - 2*pad);
        y += pt(34);
        sbui::fill(box(x, y, pt(64), pt(40)), pickercolour(), 255, pt(8));
        sbui::outline(box(x, y, pt(64), pt(40)), max(pt(1), 1.0f), 0x5A6680, 255, pt(8));
        sbui::text("hex", x + pt(80), y + pt(10), pt(18));
        bool hexchanged = sbui::textfield(7000, box(x + pt(120), y + pt(4), pt(120), pt(32)), picker.hex, 7, NULL, pt(18));
        if(sbui::submitted(7000) || (hexchanged && strlen(picker.hex) == 6))
        {
            int col = int(strtoul(picker.hex, NULL, 16)) & 0xFFFFFF;
            picker.r = (col >> 16) & 0xFF; picker.g = (col >> 8) & 0xFF; picker.b = col & 0xFF;
            applypicker();
        }
        y += pt(56);
        const char *names[3] = { "red", "green", "blue" };
        float *vals[3] = { &picker.r, &picker.g, &picker.b };
        loopi(3)
        {
            sbui::text(names[i], x, y + pt(4), pt(17));
            if(sbui::slider(7001 + i, box(x + pt(70), y, pw - 2*pad - pt(120), pt(28)), *vals[i], 0, 255))
            {
                *vals[i] = roundf(*vals[i]);
                formatstring(picker.hex, "%06X", pickercolour());
                applypicker();
            }
            defformatstring(num, "%d", int(*vals[i]));
            sbui::text(num, all.x + pw - pad - pt(38), y + pt(4), pt(17));
            y += pt(38);
        }
        y += pt(6);
        float sw = (pw - 2*pad - 7*pt(8))/8;
        loopi(8)
        {
            box s(x + i*(sw + pt(8)), y, sw, pt(30));
            sbui::swatch(s, presetcolours[i]);
            if(sbui::hovered(s)) sbui::outline(s, max(pt(2), 1.0f), 0xFFFFFF, 255, pt(5));
            if(sbui::clicked(s))
            {
                int col = presetcolours[i];
                picker.r = (col >> 16) & 0xFF; picker.g = (col >> 8) & 0xFF; picker.b = col & 0xFF;
                formatstring(picker.hex, "%06X", col);
                applypicker();
            }
        }
        y += pt(46);
        if(sbui::button(box(all.x + pw - pad - pt(90), y, pt(90), pt(34)), "done", pt(18), 0xE05A7A, 0xFFFFFF, 0xEE7A94)) picker.open = false;
        if(picker.frame != drawcount && sbui::mousereleased() && !all.contains(sbui::mousex(), sbui::mousey()) && !sbui::menuopen()) picker.open = false;
    }

    // controls

    static const float LABELSIZE = 18, CONTROLSIZE = 17, ROWH = 42, CONTROLH = 30;

    static float controlwidth(int r, int type, const char *name, float step, const char *fmt)
    {
        float cs = pt(CONTROLSIZE);
        switch(type)
        {
            case C_TOGGLE: return pt(46);
            case C_STEPS: return sbui::stepperwidth(cs);
            case C_FIELD: return pt(116);
            case C_SLIDER: return pt(150) + pt(12) + pt(52);
            case C_PILLS: case C_PILLVALS:
            {
                vector<char *> items;
                explodelist(fmt, items);
                float w = sbui::pillswidth(items.getbuf(), items.length(), cs);
                items.deletearrays();
                return w;
            }
            case C_COLOUR: return pt(24) + pt(8) + pt(78) + pt(8) + sbui::textwidth("edit", cs) + pt(24);
            case C_KEYS:
            {
                string keys;
                defformatstring(cmd, "searchbinds [%s]", name);
                csstr(cmd, keys, sizeof(keys));
                vector<char *> list;
                explodelist(keys, list);
                float w = 0;
                loopv(list) w += sbui::textwidth(list[i], cs) + pt(40) + pt(6);
                list.deletearrays();
                return w + sbui::textwidth(sbui::capturing(9000 + r) ? "press a key" : "+ key", cs) + pt(24);
            }
            case C_BUTTON: return sbui::textwidth(fmt, cs) + pt(28);
            case C_TEXT: return pt(230);
        }
        return 0;
    }

    static void drawcontrol(int r, int slot, int type, const char *name, float step, const char *fmt, float x, float cy)
    {
        float cs = pt(CONTROLSIZE), ch = pt(CONTROLH), y = cy - ch/2;
        int id = 1000 + r*4 + slot;
        ident *var = varident(name);
        switch(type)
        {
            case C_TOGGLE:
            {
                if(!var) return;
                bool on = varvalue(var) != 0;
                if(sbui::toggle(box(x, cy - pt(13), pt(46), pt(26)), on)) setvalue(var, on ? 1 : 0);
                break;
            }
            case C_STEPS:
            {
                if(!var) return;
                float v = varvalue(var), hi = varhi(var);
                if(!strcmp(var->name, "sbuiscale")) { hi = min(hi, sbui::maxscale()); v = min(v, hi); }
                if(sbui::stepper(id, box(x, y, sbui::stepperwidth(cs), ch), v, varlo(var), hi, step, fmt, cs)) setvalue(var, v);
                break;
            }
            case C_FIELD:
            {
                if(!var) return;
                float v = varvalue(var);
                if(sbui::numberfield(id, box(x, y, pt(116), ch), v, varlo(var), varhi(var), fmt, cs)) setvalue(var, v);
                break;
            }
            case C_SLIDER:
            {
                if(!var) return;
                float v = varvalue(var);
                if(sbui::slider(id, box(x, y, pt(150), ch), v, varlo(var), varhi(var)))
                {
                    if(var->type == ID_VAR) v = roundf(v);
                    else v = roundf(v*100)/100;
                    setvalue(var, v);
                }
                defformatstring(num, fmt, varvalue(var));
                sbui::text(num, x + pt(162), cy - cs/2, cs);
                break;
            }
            case C_PILLS: case C_PILLVALS:
            {
                if(!var) return;
                vector<char *> items;
                explodelist(fmt, items);
                int cur = int(varvalue(var)), chosen = -1;
                if(type == C_PILLS) chosen = cur;
                else loopv(items) if(atoi(items[i]) == cur) chosen = i;
                int hit = sbui::pills(x, cy - cs*0.85f, items.getbuf(), items.length(), chosen, cs);
                if(hit >= 0) setvalue(var, type == C_PILLS ? hit : atoi(items[hit]));
                items.deletearrays();
                break;
            }
            case C_COLOUR:
            {
                if(!var) return;
                int col = int(varvalue(var));
                sbui::swatch(box(x, cy - pt(12), pt(24), pt(24)), col);
                static string hexbuf;
                string shown;
                bool typing = sbui::hasfocus(id);
                if(!typing) formatstring(shown, "%06X", col);
                char *buf = typing ? hexbuf : shown;
                box hb(x + pt(32), y, pt(78), ch);
                bool wasfocused = typing;
                bool changed = sbui::textfield(id, hb, buf, 7, NULL, cs);
                if(!wasfocused && sbui::hasfocus(id)) copystring(hexbuf, shown);
                if(sbui::submitted(id) || (changed && strlen(buf) == 6)) setvalue(var, float(int(strtoul(buf, NULL, 16)) & 0xFFFFFF));
                float bx = hb.x + hb.w + pt(8), bw = sbui::textwidth("edit", cs) + pt(24);
                if(sbui::button(box(bx, y, bw, ch), "edit", cs, 0x2A3142, 0xF2F4F8, 0x3A4459))
                    openpicker(r, -1, col, rows[r].label, bx + bw, cy + ch);
                break;
            }
            case C_KEYS:
            {
                int capid = 9000 + r;
                int code = sbui::capturedkey(capid);
                if(code)
                {
                    const char *key = getkeyname(code);
                    if(key) { defformatstring(cmd, "bind [%s] [%s]", key, name); sbui::run(cmd); }
                }
                string keys;
                defformatstring(cmd, "searchbinds [%s]", name);
                csstr(cmd, keys, sizeof(keys));
                vector<char *> list;
                explodelist(keys, list);
                loopv(list)
                {
                    float kw = sbui::textwidth(list[i], cs) + pt(40);
                    box chip(x, y, kw, ch);
                    sbui::fill(chip, 0x2A3142, 255, pt(6));
                    sbui::outline(chip, max(pt(1), 1.0f), 0x5A6680, 255, pt(6));
                    sbui::text(list[i], x + pt(10), cy - cs/2, cs, 0xFFFFFF);
                    box del(x + kw - pt(26), y + pt(3), pt(22), ch - pt(6));
                    if(sbui::hovered(del)) sbui::fill(del, 0x3A4459, 255, pt(4));
                    sbui::text("x", del.x + (del.w - sbui::textwidth("x", cs))/2, cy - cs/2, cs, 0xF2F4F8);
                    if(sbui::clicked(del)) { defformatstring(unbind, "bind [%s] []", list[i]); sbui::run(unbind); }
                    x += kw + pt(6);
                }
                list.deletearrays();
                bool waiting = sbui::capturing(capid);
                const char *addlabel = waiting ? "press a key" : "+ key";
                float aw = sbui::textwidth(addlabel, cs) + pt(24);
                if(sbui::button(box(x, y, aw, ch), addlabel, cs, waiting ? 0xE05A7A : 0x1B2130, 0xF2F4F8, waiting ? 0xEE7A94 : 0x2A3142) && !waiting)
                    sbui::capturekey(capid);
                break;
            }
            case C_BUTTON:
            {
                float bw = sbui::textwidth(fmt, cs) + pt(28);
                if(sbui::button(box(x, y, bw, ch), fmt, cs, 0x2A3142, 0xF2F4F8, 0x3A4459)) sbui::run(name);
                break;
            }
            case C_TEXT:
            {
                if(!var || var->type != ID_SVAR) return;
                // typed text is kept until Enter or leaving the field sets it
                static string textbuf;
                static int textid = -1;
                bool typing = sbui::hasfocus(id);
                string shown;
                copystring(shown, *var->storage.s);
                if(!typing && textid == id) { if(strcmp(textbuf, shown)) setsvar(name, textbuf); textid = -1; copystring(shown, *var->storage.s); }
                char *buf = typing && textid == id ? textbuf : shown;
                sbui::textfield(id, box(x, y, pt(230), ch), buf, MAXSTRLEN, NULL, cs);
                if(!typing && sbui::hasfocus(id)) { copystring(textbuf, shown); textid = id; }
                if(sbui::submitted(id) && textid == id) { setsvar(name, textbuf); textid = -1; }
                break;
            }
        }
    }

    // special rows; with draw false only the height is worked out

    static float special(int r, int sp, const box &b, bool draw)
    {
        float cs = pt(CONTROLSIZE), ch = pt(CONTROLH), rh = pt(ROWH), cy = b.y + rh/2, right = b.x + b.w;
        switch(sp)
        {
            case SP_BANDS:
            {
                int n = csint("speedometerbandcount");
                float h = rh*(n + 1);
                if(!draw) return h;
                float y = b.y;
                loopi(n)
                {
                    float rowcy = y + rh/2, x = b.x + pt(16);
                    defformatstring(speedcmd, "speedometerband %d speed", i);
                    defformatstring(colcmd, "speedometerband %d colour", i);
                    int speed = csint(speedcmd);
                    string hex;
                    csstr(colcmd, hex, sizeof(hex));
                    int col = int(strtoul(hex, NULL, 16));
                    sbui::text("from", x, rowcy - cs/2, cs, 0xC4CAD6);
                    x += sbui::textwidth("from", cs) + pt(8);
                    float v = speed;
                    if(sbui::numberfield(8000 + i, box(x, rowcy - ch/2, pt(90), ch), v, 0, 100000, "%.0f", cs))
                    {
                        defformatstring(cmd, "speedometerbandset %d %d %s", i, int(v), hex);
                        sbui::run(cmd);
                    }
                    x += pt(98);
                    sbui::text("u/s", x, rowcy - cs/2, cs, 0xC4CAD6);
                    float rx = right - pt(34);
                    if(sbui::button(box(rx, rowcy - ch/2, pt(34), ch), "x", cs, 0x2A3142, 0xF2F4F8, 0x3A4459))
                    {
                        defformatstring(cmd, "speedometerbandremove %d", i);
                        sbui::run(cmd);
                    }
                    rx -= sbui::textwidth("edit", cs) + pt(24) + pt(8);
                    if(sbui::button(box(rx, rowcy - ch/2, sbui::textwidth("edit", cs) + pt(24), ch), "edit", cs, 0x2A3142, 0xF2F4F8, 0x3A4459))
                    {
                        defformatstring(label, "band from %d u/s", speed);
                        openpicker(r, i, col, label, rx + pt(60), rowcy + ch);
                    }
                    rx -= pt(32);
                    sbui::swatch(box(rx, rowcy - pt(12), pt(24), pt(24)), col);
                    defformatstring(sample, "%d", max(speed + 50, 50));
                    rx -= sbui::textwidth(sample, pt(20)) + pt(14);
                    sbui::text(sample, rx, rowcy - pt(10), pt(20), col);
                    y += rh;
                }
                if(sbui::button(box(b.x + pt(16), y + (rh - ch)/2, sbui::textwidth("add band", cs) + pt(28), ch), "add band", cs, 0x2A3142, 0xF2F4F8, 0x3A4459))
                    sbui::run("speedometerbandadd");
                return h;
            }
            case SP_GHOSTSOURCE:
            {
                if(!draw) return rh;
                string src, file;
                csstr("ghostchoice source", src, sizeof(src));
                const char *items[2] = { "PB", "segmented PB" };
                int chosen = !strcmp(src, "segpb") ? 1 : (!strcmp(src, "file") ? -1 : 0);
                float pw = sbui::pillswidth(items, 2, cs);
                int hit = sbui::pills(right - pw, cy - cs*0.85f, items, 2, chosen, cs);
                if(hit >= 0) sbui::run(hit ? "ghostsource segpb" : "ghostsource pb");
                if(chosen < 0)
                {
                    csstr("ghostchoice file", file, sizeof(file));
                    float fw = sbui::textwidth(file, cs);
                    sbui::text(file, right - pw - fw - pt(12), cy - cs/2, cs, 0xC4CAD6);
                }
                return rh;
            }
            case SP_GHOSTLABEL:
            {
                if(!draw) return rh;
                int id = 8100;
                if(!sbui::hasfocus(id)) csstr("ghostchoice label", ghostlabelbuf, sizeof(ghostlabelbuf));
                sbui::textfield(id, box(right - pt(230), cy - ch/2, pt(230), ch), ghostlabelbuf, sizeof(ghostlabelbuf), NULL, cs);
                if(sbui::submitted(id))
                {
                    defformatstring(cmd, "ghostlabel [%s]", ghostlabelbuf);
                    sbui::run(cmd);
                }
                return rh;
            }
            case SP_RACESTART:
            {
                if(!draw) return rh;
                int start = getvar("racestart"), count = csint("racestartcount");
                string mid;
                if(start < 0) formatstring(mid, "all %d", count); else formatstring(mid, "%d of %d", start + 1, count);
                float mw = max(sbui::textwidth(mid, cs), sbui::textwidth("888 of 888", cs)) + pt(16), bw = pt(34);
                float rw = sbui::textwidth("random", cs) + pt(24), x = right - (rw + pt(10) + bw + mw + bw);
                if(sbui::button(box(x, cy - ch/2, rw, ch), "random", cs, start < 0 ? 0xE05A7A : 0x2A3142, 0xF2F4F8, start < 0 ? 0xEE7A94 : 0x3A4459)) sbui::run("sb_racestart -1");
                x += rw + pt(10);
                if(sbui::button(box(x, cy - ch/2, bw, ch), "<", cs, 0x2A3142, 0xF2F4F8, 0x3A4459))
                {
                    defformatstring(cmd, "sb_racestart %d", max(0, start - 1));
                    sbui::run(cmd);
                }
                x += bw;
                sbui::text(mid, x + (mw - sbui::textwidth(mid, cs))/2, cy - cs/2, cs);
                x += mw;
                if(sbui::button(box(x, cy - ch/2, bw, ch), ">", cs, 0x2A3142, 0xF2F4F8, 0x3A4459))
                {
                    defformatstring(cmd, "sb_racestart %d", max(0, min(count - 1, start + 1)));
                    sbui::run(cmd);
                }
                return rh;
            }
            case SP_SPLITSETS:
            {
                string sets, chosenset;
                csstr("splitsets", sets, sizeof(sets));
                csstr("splitsetchosen", chosenset, sizeof(chosenset));
                vector<char *> list;
                explodelist(sets, list);
                float pw = sbui::pillswidth(list.getbuf(), list.length(), cs);
                bool wrap = pw > b.w*0.6f;
                float h = wrap ? rh + cs*2 : rh;
                if(draw)
                {
                    int chosen = -1;
                    loopv(list) if(!strcmp(list[i], chosenset)) chosen = i;
                    float px = wrap ? b.x + pt(16) : right - pw, py = wrap ? b.y + rh - pt(4) : cy - cs*0.85f;
                    int hit = sbui::pills(px, py, list.getbuf(), list.length(), chosen, cs);
                    if(hit >= 0) { defformatstring(cmd, "splitsetchoose [%s]", list[hit]); sbui::run(cmd); }
                }
                list.deletearrays();
                return h;
            }
            case SP_SPLITSETNAME:
            {
                if(!draw) return rh;
                float bw[3] = { sbui::textwidth("create", cs) + pt(24), sbui::textwidth("rename", cs) + pt(24), sbui::textwidth("delete", cs) + pt(24) };
                float buttonsx = right - (bw[0] + bw[1] + bw[2] + 2*pt(6)),
                      fieldx = max(buttonsx - pt(158), b.x + sbui::textwidth(rows[r].label, pt(LABELSIZE)) + pt(16));
                sbui::textfield(8200, box(fieldx, cy - ch/2, buttonsx - pt(8) - fieldx, ch), splitsetname, sizeof(splitsetname), NULL, cs);
                float x = buttonsx;
                if(sbui::button(box(x, cy - ch/2, bw[0], ch), "create", cs, 0x2A3142, 0xF2F4F8, 0x3A4459) && splitsetname[0])
                {
                    defformatstring(cmd, "splitsetnew [%s]", splitsetname);
                    if(sbui::run(cmd)) splitsetname[0] = '\0';
                }
                x += bw[0] + pt(6);
                if(sbui::button(box(x, cy - ch/2, bw[1], ch), "rename", cs, 0x2A3142, 0xF2F4F8, 0x3A4459) && splitsetname[0])
                {
                    defformatstring(cmd, "splitsetrename [%s]", splitsetname);
                    if(sbui::run(cmd)) splitsetname[0] = '\0';
                }
                x += bw[1] + pt(6);
                if(sbui::button(box(x, cy - ch/2, bw[2], ch), "delete", cs, 0x2A3142, 0xF2F4F8, 0x3A4459)) sbui::openmenu(2, x, cy + ch/2);
                return rh;
            }
            case SP_SPLITEDIT:
            {
                if(!draw) return rh;
                defformatstring(count, "%d", csint("splitcount"));
                float bw = sbui::textwidth("edit splits..", cs) + pt(28);
                if(sbui::button(box(right - bw, cy - ch/2, bw, ch), "edit splits..", cs, 0x2A3142, 0xF2F4F8, 0x3A4459)) sbui::run("sbuiclose; splitedit 1");
                sbui::text(count, right - bw - pt(12) - sbui::textwidth(count, cs), cy - cs/2, cs);
                return rh;
            }
            case SP_PICTURES:
            {
                if(pictures < 0) pictures = csint("menubackgroundscan");
                float tw = (b.w - 3*pt(8))/4, th = tw*0.56f;
                float h = pictures ? pt(6) + 2*(th + pt(8)) + rh : rh*1.5f;
                if(!draw) return h;
                if(!pictures)
                {
                    sbui::text("no pictures in backgrounds/ yet", b.x, b.y + pt(10), cs, 0xC4CAD6);
                    if(sbui::button(box(right - pt(90), b.y + pt(4), pt(90), ch), "refresh", cs, 0x2A3142, 0xF2F4F8, 0x3A4459)) pictures = -1;
                    float ow = sbui::textwidth("open folder", cs) + pt(28);
                    if(sbui::button(box(right - pt(90) - pt(8) - ow, b.y + pt(4), ow, ch), "open folder", cs, 0x2A3142, 0xF2F4F8, 0x3A4459)) sbui::run("osopenfolder backgrounds");
                    return h;
                }
                int pages = (pictures + 7)/8;
                picturepage = clamp(picturepage, 0, pages - 1);
                const char *chosen = svar("menubackgroundfile");
                loopi(8)
                {
                    int n = picturepage*8 + i;
                    if(n >= pictures) break;
                    box t(b.x + (i%4)*(tw + pt(8)), b.y + pt(6) + (i/4)*(th + pt(8)), tw, th);
                    string file;
                    defformatstring(cmd, "menubackgroundfileat %d", n);
                    csstr(cmd, file, sizeof(file));
                    if(!sbui::image(file, t, 255, pt(8))) sbui::fill(t, 0x232A3A, 255, pt(8));
                    bool on = chosen && !strcmp(chosen, file);
                    if(on || sbui::hovered(t)) sbui::outline(t, max(pt(3), 1.0f), on ? 0xE05A7A : 0xFFFFFF, 255, pt(8));
                    if(sbui::clicked(t))
                    {
                        setsvar("menubackgroundfile", file);
                        setvar("menubackground", 1);
                    }
                }
                float y = b.y + pt(6) + 2*(th + pt(8)) + (rh - ch)/2;
                if(sbui::button(box(b.x, y, pt(90), ch), "refresh", cs, 0x2A3142, 0xF2F4F8, 0x3A4459)) pictures = -1;
                float ow = sbui::textwidth("open folder", cs) + pt(28);
                if(sbui::button(box(b.x + pt(98), y, ow, ch), "open folder", cs, 0x2A3142, 0xF2F4F8, 0x3A4459)) sbui::run("osopenfolder backgrounds");
                if(pages > 1)
                {
                    defformatstring(page, "%d / %d", picturepage + 1, pages);
                    float pw = sbui::textwidth(page, cs);
                    if(sbui::button(box(right - pt(34), y, pt(34), ch), ">", cs, 0x2A3142, 0xF2F4F8, 0x3A4459)) picturepage = (picturepage + 1)%pages;
                    sbui::text(page, right - pt(34) - pt(10) - pw, y + (ch - cs)/2, cs);
                    if(sbui::button(box(right - pt(34) - pt(20) - pw - pt(34), y, pt(34), ch), "<", cs, 0x2A3142, 0xF2F4F8, 0x3A4459)) picturepage = (picturepage + pages - 1)%pages;
                }
                return h;
            }
            case SP_HUBSTATUS: case SP_WITNESSSTATUS:
            {
                bool hub = sp == SP_HUBSTATUS;
                vector<char *> lines;
                vector<const char *> actions, labels;
                string s;
                csstr(hub ? "concatword (hubstatuscolour) (hubstatus)" : "concatword (witnessstatuscolour) (witnessstatus)", s, sizeof(s));
                lines.add(newstring(s));
                if(hub)
                {
                    csstr("hubstatus", s, sizeof(s));
                    bool connected = !strcmp(s, "connected");
                    if(connected)
                    {
                        csstr("hubname", s, sizeof(s));
                        defformatstring(name, "name: %s", s[0] ? s : "\f3none yet");
                        lines.add(newstring(name));
                        csstr("hubnamerefusal", s, sizeof(s));
                        if(s[0]) { defformatstring(refusal, "\f3%s", s); lines.add(newstring(refusal)); }
                        csstr("sb_hubstatusline", s, sizeof(s));
                        if(s[0]) lines.add(newstring(s));
                        if(csint("sb_hubstatusline 1")) { actions.add("hubstopspectate"); labels.add("stop spectating"); }
                        if(csint("sb_hubstatusline 2")) { actions.add("hubgo"); labels.add("go to their map"); actions.add("hubleave"); labels.add("leave"); }
                    }
                    if(csint("hubkeychanged"))
                    {
                        lines.add(newstring("\f3this address shows a different key than the one saved"));
                        csstr("hubnewkey", s, sizeof(s));
                        defformatstring(key, "\f3new key: %s", s);
                        lines.add(newstring(key));
                        actions.add("hubtrustnewkey"); labels.add("trust the new key");
                    }
                }
                else
                {
                    const char *host = svar("witnesshost"), *hubhost = svar("hubwitnesshost");
                    if((!host || !host[0]) && hubhost && hubhost[0])
                    {
                        defformatstring(inuse, "in use: %s:%d (from the hub)", hubhost, getvar("hubwitnessport"));
                        lines.add(newstring(inuse));
                    }
                    else
                    {
                        const char *ck = svar("witnesskey"), *sk = svar("witnesssignkey");
                        defformatstring(c, "channel key: %s", ck && ck[0] ? ck : "not known yet");
                        defformatstring(k, "signing key: %s", sk && sk[0] ? sk : "not known yet");
                        lines.add(newstring(c));
                        lines.add(newstring(k));
                    }
                    if(csint("witnesskeychanged"))
                    {
                        lines.add(newstring("\f3this address shows a different key than the one saved"));
                        csstr("witnessnewkey", s, sizeof(s));
                        defformatstring(key, "\f3new key: %s", s);
                        lines.add(newstring(key));
                        actions.add("witnesstrustnewkey"); labels.add("trust the new key");
                    }
                }
                float ls = pt(LABELSIZE + 1), gap = ls*0.45f, indent = sbui::textwidth(rows[r].label, pt(LABELSIZE)) + pt(36), tw = b.w - indent;
                float top = b.y + pt(ROWH)/2 - ls/2, texth = 0;
                loopv(lines) texth += sbui::textblock(lines[i], 0, 0, ls, tw, 0, 0, false) + gap;
                float h = top - b.y + texth + (actions.length() ? ch + pt(6) : 0) + pt(8);
                if(draw)
                {
                    float y = top;
                    loopv(lines) y += sbui::textblock(lines[i], b.x + indent, y, ls, tw, 0xF2F4F8) + gap;
                    float x = b.x + indent;
                    loopv(actions)
                    {
                        float bw = sbui::textwidth(labels[i], cs) + pt(24);
                        if(sbui::button(box(x, y + pt(4), bw, ch), labels[i], cs, 0x2A3142, 0xF2F4F8, 0x3A4459)) sbui::run(actions[i]);
                        x += bw + pt(6);
                    }
                }
                lines.deletearrays();
                return h;
            }
            case SP_BOUNCEFREEZE: case SP_STUCKSCAN:
            {
                if(!draw) return rh;
                const char *label = sp == SP_BOUNCEFREEZE ? (csint("practicebouncefrozen") ? "unfreeze edge" : "freeze edge") : (csint("practicestuckscanning") ? "stop finding" : "find on this map");
                float bw = sbui::textwidth(label, cs) + pt(28);
                if(sbui::button(box(right - bw, cy - ch/2, bw, ch), label, cs, 0x2A3142, 0xF2F4F8, 0x3A4459))
                    sbui::run(sp == SP_BOUNCEFREEZE ? "practicebouncefreeze" : "practicestuckmapscan");
                return rh;
            }
            case SP_FFMPEG:
            {
                if(!draw) return rh;
                drawffmpegpath(b.x + b.w*0.35f, right, cy, cs, ch, true);
                return rh;
            }
            case SP_RENDERCUSTOM:
            {
                if(!draw) return rh;
                ident *wv = varident("replayrendercustomw"), *hv = varident("replayrendercustomh");
                if(!wv || !hv) return rh;
                float x = right - (pt(100)*2 + pt(30));
                float v = varvalue(wv);
                if(sbui::numberfield(8300, box(x, cy - ch/2, pt(100), ch), v, varlo(wv), varhi(wv), "%.0f", cs)) setvalue(wv, v);
                sbui::text("x", x + pt(100) + pt(10), cy - cs/2, cs);
                v = varvalue(hv);
                if(sbui::numberfield(8301, box(x + pt(130), cy - ch/2, pt(100), ch), v, varlo(hv), varhi(hv), "%.0f", cs)) setvalue(hv, v);
                return rh;
            }
        }
        return rh;
    }

    static bool fullwidthspecial(int r)
    {
        if(rows[r].type1 != C_SPECIAL) return false;
        int sp = int(rows[r].step1);
        return sp == SP_PICTURES || sp == SP_BANDS;
    }

    // the width of a row's controls; aw is the width of the axis letter put in front of each of an x / y pair
    static float rowcontrolswidth(int r, float &aw)
    {
        const settingrow &row = rows[r];
        float w1 = controlwidth(r, row.type1, row.name1, row.step1, row.fmt1);
        float w2 = row.type2 ? controlwidth(r, row.type2, row.name2, row.step2, row.fmt2) : 0;
        bool axes = row.type2 && row.name1 && row.name2 && row.name1[strlen(row.name1)-1] == 'x' && row.name2[strlen(row.name2)-1] == 'y';
        aw = axes ? sbui::textwidth("x", pt(CONTROLSIZE)) + pt(8) : 0;
        return aw + w1 + (w2 ? pt(14) + aw + w2 : 0);
    }

    // a row whose label and controls don't fit side by side gets its controls on a second line
    static const float WRAPGAP = 16, CHANGEDMARK = 14;
    static bool rowwraps(int r, float w)
    {
        if(rows[r].type1 == C_SPECIAL) return false;
        float aw;
        return sbui::textwidth(rows[r].label, pt(LABELSIZE)) + pt(CHANGEDMARK) + pt(WRAPGAP) + rowcontrolswidth(r, aw) > w;
    }

    static float rowheight(int r, float w)
    {
        if(rows[r].type1 == C_SPECIAL)
        {
            int sp = int(rows[r].step1);
            float h = special(r, sp, box(0, 0, w, 0), false);
            return fullwidthspecial(r) ? pt(ROWH) - pt(8) + h : h;
        }
        return rowwraps(r, w) ? 2*pt(ROWH) - pt(8) : pt(ROWH);
    }

    static const char *formatdefault(int r, int slot, char *out, int len)
    {
        const char *d = defaults[r][slot];
        int type = slot ? rows[r].type2 : rows[r].type1;
        if(!d) { out[0] = '\0'; return out; }
        if(type == C_TOGGLE) copystring(out, atoi(d) ? "on" : "off", len);
        else if(type == C_COLOUR) copystring(out, d[0] == '0' && d[1] == 'x' ? d + 2 : d, len);
        else if(type == C_PILLS)
        {
            vector<char *> items;
            explodelist(rows[r].fmt1, items);
            int i = atoi(d);
            copystring(out, items.inrange(i) ? items[i] : d, len);
            items.deletearrays();
        }
        else if(!d[0]) copystring(out, "empty", len);
        else copystring(out, d, len);
        return out;
    }

    static void drawrow(int r, const box &b)
    {
        const settingrow &row = rows[r];
        float ls = pt(LABELSIZE), cy = b.y + pt(ROWH)/2;
        bool changed = rowedited(r);
        bool wraps = rowwraps(r, b.w);
        box hover(b.x - pt(10), b.y, b.w + pt(20), row.type1 == C_SPECIAL || wraps ? b.h : pt(ROWH));
        if(sbui::hovered(hover)) sbui::fill(hover, 0x1B2130, 255, pt(8));

        float cw = 0;
        if(row.type1 != C_SPECIAL)
        {
            float aw, as = pt(CONTROLSIZE);
            cw = rowcontrolswidth(r, aw);
            float w1 = controlwidth(r, row.type1, row.name1, row.step1, row.fmt1);
            float x = max(b.x + b.w - cw, b.x), ccy = wraps ? cy + pt(ROWH) - pt(8) : cy;
            if(aw) sbui::text("x", x, ccy - as/2, as, 0xD5DAE3);
            drawcontrol(r, 0, row.type1, row.name1, row.step1, row.fmt1, x + aw, ccy);
            if(row.type2)
            {
                float x2 = x + aw + w1 + pt(14);
                if(aw) sbui::text("y", x2, ccy - as/2, as, 0xD5DAE3);
                drawcontrol(r, 1, row.type2, row.name2, row.step2, row.fmt2, x2 + aw, ccy);
            }
        }
        const char *tagvar = row.type1 != C_KEYS && row.type1 != C_BUTTON && row.type1 != C_SPECIAL ? row.name1 : NULL,
                   *tagvar2 = row.type2 && row.type2 != C_KEYS && row.type2 != C_BUTTON ? row.name2 : NULL,
                   *tagaction = row.type1 == C_KEYS ? row.name1 : NULL;
        float tagw = profilesui::tag(tagvar, tagvar2, tagaction, 0, 0, false);
        float labelw = max(b.w - (wraps ? 0 : cw + pt(WRAPGAP)) - (changed ? pt(CHANGEDMARK) : 0) - tagw, pt(40));
        box labelbox(b.x, b.y, min(sbui::textwidth(row.label, ls), labelw) + (changed ? pt(14) : 0), pt(ROWH));
        drawlabel(row.label, b.x, cy - ls/2, ls, 0xF2F4F8, labelw);
        if(changed) sbui::fill(box(b.x + min(sbui::textwidth(row.label, ls), labelw) + pt(7), cy - pt(3.5f), pt(7), pt(7)), 0xE05A7A, 255, pt(3.5f));
        if(tagw) profilesui::tag(tagvar, tagvar2, tagaction, b.x + min(sbui::textwidth(row.label, ls), labelw) + (changed ? pt(CHANGEDMARK) + pt(4) : pt(8)), cy, true);
        if(row.type1 == C_SPECIAL)
        {
            int sp = int(row.step1);
            if(fullwidthspecial(r)) special(r, sp, box(b.x, b.y + pt(ROWH) - pt(8), b.w, b.h - pt(ROWH) + pt(8)), true);
            else special(r, sp, b, true);
        }

        string foot = "", d0, d1;
        ident *var = row.type1 == C_KEYS || row.type1 == C_BUTTON ? NULL : varident(row.name1);
        if(row.type1 == C_KEYS) formatstring(foot, "\"/bind KEY %s\"", row.name1);
        else if(var)
        {
            formatdefault(r, 0, d0, sizeof(d0));
            ident *var2 = row.type2 && row.type2 != C_KEYS && row.type2 != C_BUTTON ? varident(row.name2) : NULL;
            if(var2)
            {
                formatdefault(r, 1, d1, sizeof(d1));
                formatstring(foot, "\"default %s, %s\" /%s /%s", d0, d1, row.name1, row.name2);
            }
            else if(defaults[r][0]) formatstring(foot, "\"default %s\" /%s", d0, row.name1);
            else formatstring(foot, "/%s", row.name1);
        }
        if(changed) concatstring(foot, " changed");
        sbui::tooltip(labelbox, row.label, row.tip, foot);
    }

    // card previews

    // HUD previews: the game's own drawers with sample values, moved so the area they covered last
    // frame sits in the middle of the box

    enum { PREVIEW_TIMER = 0, PREVIEW_SPEEDOMETER, PREVIEW_SPLITS, PREVIEW_STATS, NUMPREVIEWS };
    static float previewarea[NUMPREVIEWS][4] = { { 1, 1, 0, 0 }, { 1, 1, 0, 0 }, { 1, 1, 0, 0 }, { 1, 1, 0, 0 } };

    static int previewof(const char *section)
    {
        if(!strcmp(section, "Run timer")) return PREVIEW_TIMER;
        if(!strcmp(section, "Speedometer")) return PREVIEW_SPEEDOMETER;
        if(!strcmp(section, "Splits")) return PREVIEW_SPLITS;
        if(!strcmp(section, "Stats panel")) return PREVIEW_STATS;
        return -1;
    }

    static const float PREVIEWPAD = 24, PREVIEWMAXH = 150;

    // the size the area last drawn is shown at in a box pw wide: real size, or smaller to fit
    static float previewscale(int p, float pw)
    {
        const float *a = previewarea[p];
        if(a[0] > a[2]) return 1;
        return min(min(1.0f, (pw - pt(PREVIEWPAD))/max(a[2] - a[0], 1.0f)), (pt(PREVIEWMAXH) - pt(PREVIEWPAD))/max(a[3] - a[1], 1.0f));
    }

    // a preview that would shrink a lot beside the title gets the card's whole width under it
    static bool previewwide(const char *section, float cardw)
    {
        int p = previewof(section);
        return p >= 0 && previewscale(p, cardw*0.5f - pt(18)) < 0.7f;
    }

    static float previewheight(const char *section, float pw)
    {
        int p = previewof(section);
        if(p < 0) return 0;
        const float *a = previewarea[p];
        float h = a[0] <= a[2] ? (a[3] - a[1])*previewscale(p, pw) : 0;
        return clamp(h + pt(PREVIEWPAD), pt(56), pt(PREVIEWMAXH));
    }

    static void drawpreview(const char *section, const box &b)
    {
        sbui::fill(b, 0x0B0D12, 255, pt(8));
        int p = previewof(section), w = 0, h = 0;
        if(p < 0) return;
        sbui::screensize(w, h);
        float *last = previewarea[p];
        hudpreviewarea[0] = hudpreviewarea[1] = 1;
        hudpreviewarea[2] = hudpreviewarea[3] = 0;
        float k = previewscale(p, b.w), ax = 0, ay = 0;
        if(last[0] <= last[2]) { ax = (last[0] + last[2])/2; ay = (last[1] + last[3])/2; }
        sbui::beginclip(b);
        pushhudmatrix();
        hudmatrix.translate(b.x + b.w/2, b.y + b.h/2, 0);
        hudmatrix.scale(k, k, 1);
        hudmatrix.translate(-ax, -ay, 0);
        flushhudmatrix();
        hudpreview = true;
        switch(p)
        {
            case PREVIEW_TIMER: drawruntimer(w, h); break;
            case PREVIEW_SPEEDOMETER: drawspeedometer(w, h); break;
            case PREVIEW_SPLITS: drawsplitlines(w, h); break;
            case PREVIEW_STATS: drawrunstats(w, h); break;
        }
        hudpreview = false;
        pophudmatrix();
        sbui::endclip();
        memcpy(last, hudpreviewarea, sizeof(hudpreviewarea));
        if(last[0] > last[2])
        {
            float ts = pt(16), tw = sbui::textwidth("hidden", ts);
            sbui::text("hidden", b.x + (b.w - tw)/2, b.y + (b.h - ts)/2, ts, 0xD5DAE3);
        }
    }

    // a card: the rows of one section, under its title

    struct card { int first, last; float h; char title[128]; };

    static float cardrowsheight(const card &c, float w, const vector<int> &shown)
    {
        float h = 0;
        loopv(shown) if(shown[i] >= c.first && shown[i] <= c.last) h += rowheight(shown[i], w);
        return h;
    }

    static void drawcard(const card &c, const box &b, const vector<int> &shown)
    {
        sbui::fill(b, 0x161A23, 255, pt(14));
        float pad = pt(18), y = b.y + pt(14);
        const char *section = rows[c.first].section;
        float titlesize = pt(21);
        bool wide = previewwide(section, b.w);
        float pw = wide ? b.w - 2*pad : b.w*0.5f - pad, ph = previewheight(section, pw);
        sbui::text(c.title, b.x + pad, y + (ph && !wide ? (ph - titlesize)/2 : 0), titlesize, 0xFFFFFF, 255, ph && !wide ? b.w*0.45f : b.w - 2*pad);
        if(wide) y += titlesize + pt(10);
        if(ph)
        {
            drawpreview(section, box(b.x + b.w - pad - pw, y, pw, ph));
            y += ph + pt(8);
        }
        else y += titlesize + pt(10);
        float rw = b.w - 2*pad;
        loopv(shown)
        {
            int r = shown[i];
            if(r < c.first || r > c.last) continue;
            float rh = rowheight(r, rw);
            drawrow(r, box(b.x + pad, y, rw, rh));
            y += rh;
        }
    }

    static float cardheight(const card &c, float w, const vector<int> &shown)
    {
        const char *section = rows[c.first].section;
        bool wide = previewwide(section, w);
        float ph = previewheight(section, wide ? w - 2*pt(18) : w*0.5f - pt(18));
        return pt(14) + (wide ? pt(21) + pt(10) : 0) + (ph ? ph + pt(8) : pt(21) + pt(10)) + cardrowsheight(c, w - 2*pt(18), shown) + pt(10);
    }

    // group icons, drawn from shapes

    static void drawicon(int g, const box &b, int colour)
    {
        float lw = max(pt(2), 1.0f), x = b.x, y = b.y, s = b.w;
        switch(g)
        {
            case G_DISPLAY:
                sbui::outline(box(x, y + s*0.1f, s, s*0.62f), lw, colour, 255, pt(3));
                sbui::fill(box(x + s*0.46f, y + s*0.72f, s*0.08f, s*0.14f), colour);
                sbui::fill(box(x + s*0.28f, y + s*0.84f, s*0.44f, lw), colour);
                break;
            case G_GHOSTS:
                sbui::fill(box(x + s*0.15f, y + s*0.05f, s*0.7f, s*0.85f), colour, 255, s*0.35f, sbui::TOPLEFT | sbui::TOPRIGHT);
                sbui::fill(box(x + s*0.32f, y + s*0.32f, s*0.12f, s*0.14f), 0x0B0D12, 255, s*0.06f);
                sbui::fill(box(x + s*0.56f, y + s*0.32f, s*0.12f, s*0.14f), 0x0B0D12, 255, s*0.06f);
                break;
            case G_RUNS:
                sbui::fill(box(x + s*0.2f, y + s*0.05f, lw, s*0.9f), colour);
                sbui::triangle(x + s*0.2f + lw, y + s*0.08f, x + s*0.85f, y + s*0.28f, x + s*0.2f + lw, y + s*0.5f, colour);
                break;
            case G_PRACTICE:
                sbui::outline(box(x + s*0.05f, y + s*0.05f, s*0.9f, s*0.9f), lw, colour, 255, s*0.45f);
                sbui::fill(box(x + s*0.35f, y + s*0.35f, s*0.3f, s*0.3f), colour, 255, s*0.15f);
                break;
            case G_CONTROLS:
                sbui::outline(box(x, y + s*0.22f, s, s*0.56f), lw, colour, 255, pt(3));
                loopi(3) sbui::fill(box(x + s*(0.18f + i*0.24f), y + s*0.36f, s*0.14f, s*0.1f), colour);
                sbui::fill(box(x + s*0.25f, y + s*0.56f, s*0.5f, s*0.08f), colour);
                break;
            case G_REPLAYS:
                sbui::outline(box(x + s*0.05f, y + s*0.05f, s*0.9f, s*0.9f), lw, colour, 255, s*0.45f);
                sbui::triangle(x + s*0.4f, y + s*0.3f, x + s*0.72f, y + s*0.5f, x + s*0.4f, y + s*0.7f, colour);
                break;
            case G_ONLINE:
                sbui::outline(box(x + s*0.05f, y + s*0.05f, s*0.9f, s*0.9f), lw, colour, 255, s*0.45f);
                sbui::outline(box(x + s*0.3f, y + s*0.05f, s*0.4f, s*0.9f), lw, colour, 255, s*0.2f);
                sbui::fill(box(x + s*0.05f, y + s*0.5f - lw/2, s*0.9f, lw), colour);
                break;
            case G_PROFILES:
                sbui::icon("person", x, y, s, colour);
                break;
        }
    }

    // lays out cards in two columns, each card going to the shorter one; returns the content height
    static float layoutcards(const vector<card> &cards, const vector<int> &shown, float x, float y, float w, bool draw, float viewtop, float viewbottom)
    {
        float gap = pt(14), cw = (w - gap)/2, coly[2] = { y, y };
        loopv(cards)
        {
            float h = cardheight(cards[i], cw, shown);
            int col = coly[1] < coly[0] ? 1 : 0;
            box b(x + col*(cw + gap), coly[col], cw, h);
            if(draw && b.y + b.h >= viewtop && b.y <= viewbottom) drawcard(cards[i], b, shown);
            coly[col] += h + gap;
        }
        return max(coly[0], coly[1]) - y;
    }

    // a key row of the controls tab that also sits in the setting it belongs to: search shows that one
    static bool keytabcopy(int r)
    {
        const settingrow &row = rows[r];
        if(row.type1 != C_KEYS || row.group != G_CONTROLS) return false;
        loopi(NUMROWS) if(rows[i].group != G_CONTROLS && rows[i].type1 == C_KEYS && !strcmp(rows[i].name1, row.name1)) return true;
        return false;
    }

    static void collectcards(vector<card> &cards, vector<int> &shown, int group, bool searching)
    {
        loopi(NUMROWS)
        {
            if((!searching && rows[i].group != group) || !rowvisible(i) || (searching && !rowmatches(i))) continue;
            if(searching && keytabcopy(i)) continue;
            shown.add(i);
            if(cards.length() && rows[cards.last().first].group == rows[i].group && !strcmp(rows[cards.last().first].section, rows[i].section))
            {
                cards.last().last = i;
                continue;
            }
            card &c = cards.add();
            c.first = c.last = i;
            c.h = 0;
            if(searching) formatstring(c.title, "%s > %s", groupnames[rows[i].group], rows[i].section);
            else copystring(c.title, rows[i].section);
        }
    }

    static void drawsettings(float w, float h)
    {
        static int openingseen = -1;
        if(openingseen != sbui::uiopenings())
        {
            openingseen = sbui::uiopenings();
            snapshot(opened);
        }
        drawcount++;
        bool overmap = !mainmenu;
        sbui::block(picker.open);
        sbui::fill(box(0, 0, w, h), 0x10131A, 185);
        parsequery();
        bool searching = terms.length() > 0;

        // top bar over the map's picture
        float barh = pt(96), pad = pt(24);
        box bar(0, 0, w, barh);
        const char *map = getclientmap();
        bool pic = false;
        if(overmap && map && map[0])
        {
            defformatstring(path, "packages/base/%s.jpg", map);
            pic = sbui::image(path, bar);
        }
        sbui::fill(bar, 0x0B0D12, pic ? 185 : 140);
        sbui::text("settings", pad, pt(16), pt(44), 0xFFFFFF);
        defformatstring(sub, "speedbraten%s%s", overmap && map && map[0] ? "  -  on " : "", overmap && map ? map : "");
        sbui::text(sub, pad, pt(64), pt(18), 0xDDE2EC);
        float sx = pad + pt(240);
        sbui::text("Search", sx, pt(37), pt(21));
        sx += sbui::textwidth("Search", pt(21)) + pt(12);
        float closew = sbui::textwidth("close", pt(17)) + pt(56), pickw = profilesui::pickerwidth(pt(18));
        float pickx = w - pad - closew - pt(24) - pickw, searchw = clamp(pickx - pt(24) - pt(50) - sx, pt(160), pt(460));
        sbui::textfield(1, box(sx, pt(28), searchw, pt(42)), query, sizeof(query), NULL, pt(21), sbui::FIELD_KEEPFOCUS);
        if(query[0] && sbui::button(box(sx + searchw + pt(8), pt(28), pt(42), pt(42)), "x", pt(21), 0x1B2130, 0xF2F4F8, 0x2A3142)) query[0] = '\0';
        profilesui::picker(box(pickx, pt(27), pickw, pt(42)), pt(18));
        if(sbui::iconbutton(box(w - pad - closew, pt(27), closew, pt(42)), "x", "close", pt(17), 0x1B2130, 0xF2F4F8, 0x2A3142)) { sbui::closescreen(); return; }
        sbui::fill(box(0, barh, w, pt(2)), 0xE05A7A);

        // groups
        vector<card> cards;
        vector<int> shown;
        collectcards(cards, shown, curgroup, searching);
        int counts[NUMGROUPS] = { 0 };
        if(searching) loopv(shown) counts[rows[shown[i]].group]++;
        float navw = pt(230), top = barh + pt(2);
        sbui::fill(box(0, top, navw, h - top), 0x0B0D12, 200);
        #define GROUPBOX(i) box(pt(12), top + pt(16) + (i)*pt(50), navw - pt(24), pt(44))
        loopi(NUMGROUPS)
        {
            box gb = GROUPBOX(i);
            sbui::feedback f = sbui::animate(gb, 0);
            if(f.hover > 0 && (searching || curgroup != i)) sbui::fill(gb, 0x1B2130, int(255*f.hover), pt(8));
            sbui::ripples(gb, pt(8));
        }
        if(!searching) sbui::fill(sbui::glide(GROUPBOX(0), GROUPBOX(curgroup)), 0xE05A7A, 255, pt(8));
        loopi(NUMGROUPS)
        {
            box gb = GROUPBOX(i);
            bool dim = searching && !counts[i];
            int fg = dim ? 0x5A6372 : 0xF2F4F8;
            drawicon(i, box(gb.x + pt(14), gb.y + pt(11), pt(22), pt(22)), fg);
            sbui::text(groupnames[i], gb.x + pt(50), gb.y + pt(11), pt(21), fg);
            if(searching && counts[i])
            {
                defformatstring(n, "%d", counts[i]);
                float nw = sbui::textwidth(n, pt(16)) + pt(18);
                box nb(gb.x + gb.w - nw - pt(10), gb.y + pt(11), nw, pt(22));
                sbui::fill(nb, 0x2A3142, 255, pt(11));
                sbui::text(n, nb.x + pt(9), nb.y + pt(3), pt(16));
            }
            if(sbui::clicked(gb)) { if(i == G_PROFILES && curgroup != i) profilesui::opened(); curgroup = i; query[0] = '\0'; }
        }
        #undef GROUPBOX

        // page title, then the cards
        float cx = navw + pad, cw = w - cx - pad, y = top + pt(16);
        int changed = 0;
        if(searching)
        {
            defformatstring(title, "%d result%s", shown.length(), shown.length() == 1 ? "" : "s");
            sbui::text(title, cx, y, pt(32), 0xFFFFFF);
            if(alsoterms.length())
            {
                string also = "also searched: ";
                loopv(alsoterms) { if(i) concatstring(also, ", "); concatstring(also, alsoterms[i]); }
                sbui::text(also, cx + sbui::textwidth(title, pt(32)) + pt(20), y + pt(10), pt(18), 0xDDE2EC, 255, cw - sbui::textwidth(title, pt(32)) - pt(20));
            }
        }
        else
        {
            sbui::text(groupnames[curgroup], cx, y, pt(32), 0xFFFFFF);
            loopv(shown) if(rowedited(shown[i])) changed++;
            if(changed)
            {
                defformatstring(label, "undo %d change%s", changed, changed == 1 ? "" : "s");
                float bw = sbui::textwidth(label, pt(17)) + pt(28);
                box rb(cx + cw - bw, y + pt(2), bw, pt(32));
                if(sbui::button(rb, label, pt(17), 0x1B2130, 0xF2F4F8, 0x2A3142)) sbui::openmenu(3, rb.x + rb.w, rb.y + rb.h + pt(4));
            }
        }
        y += pt(52);
        if(!searching && curgroup == G_PROFILES)
        {
            profilesui::page(cx, y, cw, h - y - pt(20));
            profilesui::pickermenu();
            sbui::block(false);
            if(picker.open) drawpicker(w, h);
            return;
        }
        box view(navw, y, w - navw, h - y);
        float content = layoutcards(cards, shown, cx, 0, cw, false, 0, 0) + pt(16);
        float off = sbui::scroll(searching ? 99 : 100 + curgroup, view, content);
        sbui::beginclip(view);
        layoutcards(cards, shown, cx, y - off, cw, true, view.y, view.y + view.h);
        if(searching && shown.empty()) sbui::text("nothing matches", cx, y + pt(10), pt(20), 0xC4CAD6);
        sbui::endclip();

        // confirmations last, so nothing is drawn over them
        if(changed)
        {
            defformatstring(confirm, "put back %d setting%s", changed, changed == 1 ? "" : "s");
            const char *items[1] = { confirm };
            if(sbui::menu(3, items, 1, pt(18)) == 0) loopv(shown) if(rowedited(shown[i])) undorow(shown[i]);
        }
        if(sbui::menuopen())
        {
            string chosenset;
            csstr("splitsetchosen", chosenset, sizeof(chosenset));
            defformatstring(confirm, "delete split set %s", chosenset);
            const char *items[1] = { confirm };
            if(sbui::menu(2, items, 1, pt(CONTROLSIZE)) == 0) sbui::run("splitsetdelete");
        }
        if(profilesui::pickermenu()) { curgroup = G_PROFILES; query[0] = '\0'; profilesui::opened(); }

        sbui::block(false);
        if(picker.open) drawpicker(w, h);
    }

    // settings toggles the screen; settings Ghosts opens that group, settings anything else searches it
    static void settingscmd(const char *what)
    {
        const char *open = sbui::openscreenname();
        bool isopen = open && !strcmp(open, "settings");
        if(!what[0] && isopen) { sbui::closescreen(); return; }
        if(what[0])
        {
            int g = -1;
            loopi(NUMGROUPS) if(!strcasecmp(groupnames[i], what)) g = i;
            if(g >= 0) { curgroup = g; query[0] = '\0'; }
            else copystring(query, what);
        }
        if(!isopen)
        {
            pictures = -1;
            picker.open = false;
            sbui::openscreen("settings");
        }
    }
    ICOMMAND(settings, "s", (char *what), settingscmd(what));

    static bool onamap() { return !mainmenu && game::getclientmap()[0]; }

    static bool settingsback()
    {
        if(curgroup == G_PROFILES && profilesui::back()) return true;
        if(!picker.open) return false;
        picker.open = false;
        return true;
    }

    static struct settingsregister
    {
        settingsregister()
        {
            sbui::addscreen("settings", drawsettings, settingsback);
            sbui::addcornerbutton("stats", "stats", 30);
            sbui::addcornerbutton("board", "board", 40, onamap);
            sbui::addcornerbutton("settings", "settings", 50);
        }
    } settingsregistered;
}
