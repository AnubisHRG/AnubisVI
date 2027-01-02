#include "gamemods/rewind.hpp"

#include "gamemods/tv.hpp"
#include "misc/my_music.hpp"

using namespace ol;

/*
 * Time rewind: hold L1 + R1 and the last seconds play backwards, Leonida style, with what
 * this menu can reach. While the switch is on, a ring of snapshots is taken 20 times a
 * second: the player (with wanted stars, weapon, seat and ammo), the vehicle they sit in,
 * and the nearest vehicles, people and objects around them, a mission's own entities
 * (origin 7) left out; permanent ones (origin 6: parked and map-placed) are tracked.
 * Holding L1 + R1 with the menu closed scrubs that ring backwards at the chosen speed,
 * writing each entity where it was, frozen, with the game slowed to a tenth and the
 * buttons hidden from it. Letting go is destructive, as in Leonida: the history after the
 * moment reached is thrown away, health, wanted stars, weapon and ammo (only ever given
 * back, never taken) are restored, everybody is unfrozen with the speed they had then,
 * and recording carries on from there. Holding on at the oldest moment keeps the effect
 * and the sound alive without moving.
 *
 * What it cannot do, because the offsets for it are not known: vehicle damage, dirt,
 * fuel and doors, armour, the clock and the weather, tasks and ragdoll poses, and
 * entities that have despawned since. The reverse sound is not the game's own sound
 * played backwards either: the radio is ducked and a loop is played over it. The one
 * sample ring the menu owns belongs to My Music and the television, so it is not touched,
 * and rewind will not start while Custom TV or My Music is on.
 */

bool rewindOn;
int32_t rewindSpeed;
bool rewindSound;
int32_t rewindEffect;
int32_t rewindStrength;
int32_t rewindTrail;

namespace {

constexpr int32_t mostFrames = 302;          /* 302 snapshots at 20 a second: just over 15 seconds */
constexpr uint64_t sampleEvery = 50'000;     /* microseconds between snapshots */
constexpr uint64_t mostHistory = 15'000'000; /* usable history, as Leonida caps it */
constexpr uint64_t leastHistory = 220'000;   /* playback does not start on less than this */
constexpr uint64_t longestGap = 2'000'000;   /* a longer frame is a loading screen: start over. A hitch
                                              * (menu opening, a screenshot, a heavy snapshot at 60 FPS
                                              * unlock) is far shorter and must not throw the history away */
constexpr int32_t graceFrames = 12;          /* both buttons must arrive within this, or neither counts */
constexpr float mostSpeed = 300.0F;          /* faster than this is a bad reading, not a vehicle */
constexpr float mostSpin = 200.0F;
constexpr int32_t mostVehicles = 16;
constexpr int32_t mostPeople = 24;
constexpr int32_t mostObjects = 8;
/* How far the recorder looks, matched to the nearby pages that find traffic in the same
 * streets: vehicles as the World traffic page (150 m; convoy places look 250 m, a parked
 * car 120 m), people as ped god and the ESP marks (100 m; bodyguard companions 200 m),
 * objects as Spooner's around list and the nearby pick default (40 m). The old 80/48/22 m
 * were the smallest radii of any nearby page, so a visible car down the road, its driver
 * and the props around it all fell outside and the diagnostics read v0 p0 o0 with only
 * m1 h0 skipped: the filters and handles were never the cause, the reach was. The caps
 * above are unchanged and nearest-first, so playback still moves at most 48 entities. */
constexpr float vehicleRadius = 150.0F;
constexpr float personRadius = 100.0F;
constexpr float objectRadius = 40.0F;
constexpr int32_t mostEntities = mostVehicles + mostPeople + mostObjects;
constexpr int32_t mostOccupants = 32;
constexpr uint32_t combo = buttons::l1 | buttons::r1;
constexpr uint32_t hideAll = 0xFFFE; /* nearly every button, as Leonida hides them in playback */

/* One entity in one snapshot. Heading is kept as its front and right side, which is what
 * Entity::turnTo takes back; there is no quaternion to read. */
struct Shot {
    Handle handle;
    uintptr_t object = 0;
    Vec3 position;
    Vec3 forward;
    Vec3 right;
    Vec3 velocity;
    Vec3 spin;
    int32_t health = 0;
    uint8_t kind = 0; /* EntityKind */
};

/* Who sat where, so a rider can be put back in their seat. */
struct Occupant {
    Handle person;
    Handle vehicle;
    uintptr_t personObject = 0;
    uintptr_t vehicleObject = 0;
    int32_t seat = 0;
};

struct Frame {
    uint64_t at = 0; /* on the clock, microseconds */
    Shot player;
    Shot vehicle; /* the one the player sits in, or empty */
    int32_t seat = 16;
    int32_t wanted = 0;
    Weapon weapon = Weapon::None;
    uint32_t ammoType = 0;
    int32_t ammo = 0;
    Shot entities[mostEntities];
    int32_t entityCount = 0;
    Occupant occupants[mostOccupants];
    int32_t occupantCount = 0;
};

Frame ring[mostFrames];
int32_t ringHead;  /* where the next snapshot goes */
int32_t ringCount; /* snapshots held, up to mostFrames */
uint64_t lastSampleAt;
uint64_t lastFrameAt;
uintptr_t playerObject;
Vec3 lastPlayerPlace;
bool hasLastPlace;

bool stopped;
bool rewinding;
bool heldAtOldest;
uint64_t playAt;       /* the moment being shown, on the same clock as the snapshots */
int32_t startHealth;   /* the player's health when the hold began */
int32_t startWanted;
int32_t weaponFrames;  /* playback frames since the weapon was last put right */
int32_t oneButtonFor;  /* frames only one of L1/R1 has been down; -1 once it took too long */
const char *lastRefusal = "none";

/* What playback has frozen, so letting go can give it all back. */
struct Held { Handle handle; uintptr_t object = 0; };
Held frozen[mostEntities + 2];
int32_t frozenCount;

/* Vehicles carrying somebody (the player's, or one with riders) are never frozen and
 * never have their speed zeroed: Leonida writes their transform directly and touches
 * nothing else, and freezing the car Frank sits in throws him out of it at once, after
 * which warping back into the frozen car does not take. They are only remembered here
 * so letting go can give their speed back. */
Held carried[mostEntities + 2];
bool carriedHeld[mostEntities + 2]; /* held with entityHold, so letting go must unhold it */
int32_t carriedCount;

/* Diagnostics: what the last snapshot tracked, what playback actually applied, and what
 * was skipped and why. "Only I rewind" is one of these numbers being wrong. */
int32_t trackedVehicles;
int32_t trackedPeople;
int32_t trackedObjects;
/* Raw callbacks from eachObjectNear, before the origin and handle filters below (the
 * shared visitNear has already applied the radius and left out the player, their ride
 * and removed objects, exactly as for the working nearby pages). Raw against tracked
 * says which stage lost the world: raw 0 is reach or the list, raw high and tracked 0
 * is a filter. When a raw count is 0 the nearest one in the whole list is kept too, in
 * metres or -1 for none at all, so one screenshot settles whether it was just too far. */
int32_t rawVehicles;
int32_t rawPeople;
int32_t rawObjects;
int32_t nearestVehicle = -1;
int32_t nearestPerson = -1;
int32_t skippedMission;
int32_t skippedNoHandle;
int32_t skippedIdentity; /* player/ride object identity in collectInto: the only
                          * exclusion left, and now counted like every other gate */
int32_t truncatedCandidates; /* collector evictions/rejections, sort truncation, and
                              * candidates left unexamined when a keep/frame cap stopped
                              * the snapshot loop: every remaining gate, in one count */
int32_t appliedLastFrame;
int32_t appliedVehicles;
int32_t appliedPeople;
int32_t appliedObjects;
int32_t futureHeldLastFrame;
int32_t goneLastFrame;
int32_t playbackFrames;

/* Seat diagnostics, for the row in the menu: what the seat reads now against what was
 * recorded, how often the player was thrown out mid-scrub, and how often a warp back
 * in was tried. Warps are throttled, as Leonida throttles its weapon restore: trying
 * every frame is itself a way to keep a ped out of a seat. */
int32_t seatNow = 16;
int32_t seatRecorded = 16;
int32_t ejections;
int32_t warpAttempts;
int32_t warpFrames;
bool wasSeated;

SoundVolume radioVolume("frontend_radio");
SoundLoop reverseLoop({.set = textKeyOf("underwater_sounds"), .sound = 0x88ab7c5c});
bool soundOn;

float speedFactor() {
    return 0.5F * static_cast<float>(clamp<int32_t>(rewindSpeed, 0, 3) + 1);
}

/* Identity by game object only: handle lo is not unique in a dense street
 * (tv36 tracked 0, tv37 tracked caps but applied a1). Ride excluded by identity
 * at record time, so seated transform-only/no-freeze is preserved. */
bool sameObject(uintptr_t a, uintptr_t b) { return a != 0 && a == b; }
void countApplied(uint8_t kind) {
    appliedLastFrame++;
    if (kind == static_cast<uint8_t>(EntityKind::Vehicle)) appliedVehicles++;
    else if (kind == static_cast<uint8_t>(EntityKind::Person)) appliedPeople++;
    else if (kind == static_cast<uint8_t>(EntityKind::Object)) appliedObjects++;
}

const Frame &frameAt(int32_t index) { /* 0 is the oldest held */
    return ring[(ringHead - ringCount + index + (2 * mostFrames)) % mostFrames];
}

uint64_t historySpan() {
    if (ringCount < 2) {
        return 0;
    }
    const uint64_t newest = frameAt(ringCount - 1).at;
    const uint64_t oldest = frameAt(0).at;
    return newest > oldest ? newest - oldest : 0; /* never an unsigned wrap in the diagnostics */
}

/* The clock went backwards (or was rebased): keep the history, moved so its newest
 * snapshot is now, instead of recording a frame older than the oldest and wrapping. */
void rebaseHistory(uint64_t now) {
    if (ringCount == 0) {
        lastSampleAt = 0;
        return;
    }
    const uint64_t newest = frameAt(ringCount - 1).at;
    for (int32_t i = 0; i < ringCount; i++) {
        Frame &frame = ring[(ringHead - ringCount + i + (2 * mostFrames)) % mostFrames];
        const uint64_t age = newest > frame.at ? newest - frame.at : 0;
        frame.at = now > age ? now - age : 0;
    }
    const uint64_t sampleAge = newest > lastSampleAt ? newest - lastSampleAt : 0;
    lastSampleAt = now > sampleAge ? now - sampleAge : 0;
    if (rewinding) {
        const uint64_t playAge = newest > playAt ? newest - playAt : 0;
        playAt = now > playAge ? now - playAge : 0;
    }
}

void clearHistory(const char *why) {
    ringHead = 0;
    ringCount = 0;
    lastSampleAt = 0;
    hasLastPlace = false;
    if (why) {
        lastRefusal = why;
    }
}

bool sane(const Vec3 &speed, float most) {
    return speed.x >= -most && speed.x <= most && speed.y >= -most && speed.y <= most && speed.z >= -most &&
           speed.z <= most;
}

Shot shoot(const Entity &entity, uintptr_t knownObject = 0) {
    Shot shot;
    shot.handle = entity.handle();
    shot.object = knownObject != 0 ? knownObject : entity.object();
    shot.position = entity.position();
    shot.forward = entity.forward();
    shot.right = entity.right();
    const Vec3 velocity = entity.velocity();
    shot.velocity = sane(velocity, mostSpeed) ? velocity : Vec3{};
    const Vec3 spin = entity.spin();
    shot.spin = sane(spin, mostSpin) ? spin : Vec3{};
    shot.health = entity.health();
    shot.kind = static_cast<uint8_t>(entity.kind());
    return shot;
}

/* --- Recording --------------------------------------------------------------------------------- */

/* The nearest few of one kind around the player. eachObjectNear calls back with no room for
 * anything of ours, so the collecting state is kept here. Handles are only made for the few
 * that are kept: the game has under 2000 of them to share with its scripts. */
struct Candidate {
    uintptr_t object = 0;
    float distance2 = 0.0F;
};

struct Collector {
    Candidate items[256];
    int32_t count = 0;
    int32_t keep = 0;
    int32_t farthest = -1; /* cached, so a full collector rejects in O(1): at the wider
                            * radii a dense street calls back far more than 256 times a
                            * snapshot, and rescanning for the farthest on every call
                            * was a hitch of its own */

    void reset(int32_t most) {
        count = 0;
        keep = most;
        farthest = -1;
    }

    void add(uintptr_t object, float distance2) {
        if (count < ol::count(items)) {
            if (farthest < 0 || distance2 > items[farthest].distance2) {
                farthest = count;
            }
            items[count++] = {.object = object, .distance2 = distance2};
            return;
        }
        truncatedCandidates++; /* rejected, or the farthest evicted for this one */
        if (distance2 >= items[farthest].distance2) {
            return;
        }
        items[farthest] = {.object = object, .distance2 = distance2};
        farthest = 0;
        for (int32_t i = 1; i < count; i++) {
            if (items[i].distance2 > items[farthest].distance2) {
                farthest = i;
            }
        }
    }

    /* Nearest first, and only the first few times `keep` of them: the nearest ones may
     * turn out to have no handle to spare, and they must not waste the tracked cap while
     * a slightly farther one that can be recorded is thrown away unseen. */
    void sort() {
        const int32_t most = keep * 3;
        const int32_t wanted = count < most ? count : most;
        for (int32_t i = 0; i < wanted; i++) {
            int32_t nearest = i;
            for (int32_t j = i + 1; j < count; j++) {
                if (items[j].distance2 < items[nearest].distance2) {
                    nearest = j;
                }
            }
            const Candidate swap = items[i];
            items[i] = items[nearest];
            items[nearest] = swap;
        }
        truncatedCandidates += count - wanted;
        count = wanted;
    }
};

Collector vehicles;
Collector people;
Collector objects;
Vec3 collectFrom;
uintptr_t collectPlayerObject;
uintptr_t collectVehicleObject;

void collectInto(Collector &collector, uintptr_t object) {
    if (object == collectPlayerObject || (collectVehicleObject != 0 && object == collectVehicleObject)) {
        skippedIdentity++;
        return; /* the player and their ride have their own shots, by object identity */
    }
    if (originOf(object) == 7) {
        skippedMission++;
        return; /* a mission's own entities are not ours to move; origin 6 (permanent:
                 * parked and map-placed) is most of what stands around in free roam */
    }
    /* No model check: the shot needs no model, and gating on modelOf here silently
     * dropped everything when it read 0. The working nearby pages gate on neither. */
    collector.add(object, objectPosition(object).distanceSquared(collectFrom));
}

void visitVehicle(uintptr_t object) {
    rawVehicles++; /* before every filter of ours, for the raw row */
    collectInto(vehicles, object);
}
void visitPerson(uintptr_t object) {
    rawPeople++;
    collectInto(people, object);
}
void visitObject(uintptr_t object) {
    rawObjects++;
    collectInto(objects, object);
}

/* The nearest one in the game's whole list for its kind, in metres capped at 999, or -1
 * when the list holds none but the player and their ride. Only asked when the raw count
 * inside the radius was 0, so the extra list walk happens only in the failing case and
 * the raw row can say how far the nearest traffic actually was. */
int32_t nearestInList(EntityKind kind) {
    float best = -1.0F;
    for (const uintptr_t object : EntityList(kind)) {
        if (object == collectPlayerObject || (collectVehicleObject != 0 && object == collectVehicleObject)) {
            continue;
        }
        const float away = objectPosition(object).distance(collectFrom);
        if (best < 0.0F || away < best) {
            best = away;
        }
    }
    return best < 0.0F ? -1 : (best > 999.0F ? 999 : static_cast<int32_t>(best));
}

void recordEntities(Frame &frame, const Player &player) {
    trackedVehicles = 0;
    trackedPeople = 0;
    trackedObjects = 0;
    rawVehicles = 0;
    rawPeople = 0;
    rawObjects = 0;
    nearestVehicle = -1;
    nearestPerson = -1;
    skippedMission = 0;
    skippedNoHandle = 0;
    skippedIdentity = 0;
    truncatedCandidates = 0;
    collectFrom = player.position();
    collectPlayerObject = player.object();
    collectVehicleObject = player.vehicle().object();
    vehicles.reset(mostVehicles);
    people.reset(mostPeople);
    objects.reset(mostObjects);
    eachObjectNear(EntityKind::Vehicle, vehicleRadius, visitVehicle);
    eachObjectNear(EntityKind::Person, personRadius, visitPerson);
    eachObjectNear(EntityKind::Object, objectRadius, visitObject);
    if (rawVehicles == 0) {
        nearestVehicle = nearestInList(EntityKind::Vehicle);
    }
    if (rawPeople == 0) {
        nearestPerson = nearestInList(EntityKind::Person);
    }
    vehicles.sort();
    people.sort();
    objects.sort();
    struct KindCollector {
        Collector *collector;
        EntityKind kind;
        int32_t *tracked;
    };
    const KindCollector collectors[] = {{&vehicles, EntityKind::Vehicle, &trackedVehicles},
                                        {&people, EntityKind::Person, &trackedPeople},
                                        {&objects, EntityKind::Object, &trackedObjects}};
    for (const KindCollector &each : collectors) {
        int32_t examined = 0;
        for (int32_t i = 0; i < each.collector->count && frame.entityCount < mostEntities &&
                            *each.tracked < each.collector->keep;
             i++, examined++) {
            /* A narrow spare margin: this list is already capped at 48 entities, unlike
             * the eachNear sweeps the wide 512 margin protects. With 512 kept back, a
             * busy place minted nothing at all and only the player rewound. */
            constexpr uint32_t spareHandles = 32;
            const Entity entity = Entity::of(each.collector->items[i].object, spareHandles);
            if (!entity.handle()) {
                skippedNoHandle++;
                continue; /* no handle to spare: try the next nearest instead */
            }
            /* No handle-number exclusion here: the player and their ride already never
             * enter a collector (visitNear leaves the own object out per kind, and
             * collectInto drops both by object identity, counted as i), so a lo-only
             * lo gate is redundant -- and in a dense street it was the one
             * uncounted gate that could drop everything: tv36 read raw rv108 rp106
             * ro501 with m1 h0 yet tracked v0 p0 o0, which only that gate explains
             * (the handle lo is evidently not unique against the player/ride there).
             * The ride still never enters the entities list, so the seated behaviour
             * (transform only, never frozen) is unchanged. */
            Shot shot = shoot(entity, each.collector->items[i].object);
            shot.kind = static_cast<uint8_t>(each.kind); /* the list it came from, not a re-read */
            frame.entities[frame.entityCount++] = shot;
            (*each.tracked)++;
            if (each.kind == EntityKind::Person && frame.occupantCount < mostOccupants) {
                const Person person(entity.handle()); /* kind is known from the list */
                const Vehicle vehicle = person.vehicle();
                if (vehicle) {
                    frame.occupants[frame.occupantCount++] = {
                        .person = person.handle(),
                        .vehicle = vehicle.handle(),
                        .personObject = each.collector->items[i].object,
                        .vehicleObject = vehicle.object(),
                        .seat = menu::natives::pedSeat.call<int32_t>(person),
                    };
                }
            }
        }
        truncatedCandidates += each.collector->count - examined; /* keep/frame cap stop */
    }
}

void record(const Player &player, uint64_t now) {
    Frame &frame = ring[ringHead];
    frame = {};
    frame.at = now;
    frame.player = shoot(player);
    const Vehicle vehicle = player.vehicle();
    if (vehicle) {
        /* The player's own ride is always recorded, mission/personal origin or not:
         * dropping it here made playback think Frank was on foot and set his ped
         * coordinates, teleporting him out of the car at the first scrub frame. */
        frame.vehicle = shoot(vehicle);
        frame.seat = menu::natives::pedSeat.call<int32_t>(player);
    }
    seatNow = frame.seat;
    seatRecorded = frame.seat;
    frame.wanted = player.wantedLevel();
    frame.weapon = player.inventory().currentWeapon();
    if (frame.weapon != Weapon::None) {
        frame.ammoType = menu::natives::pedAmmoType.call<uint32_t>(player, frame.weapon);
        if (frame.ammoType != 0) {
            frame.ammo = player.inventory().amountOf(static_cast<ItemId>(frame.ammoType));
        }
    }
    recordEntities(frame, player);
    ringHead = (ringHead + 1) % mostFrames;
    if (ringCount < mostFrames) {
        ringCount++;
    }
    /* The usable span is capped, even though the ring holds a snapshot or two more. */
    while (ringCount > 2 && historySpan() > mostHistory) {
        ringCount--;
    }
    lastSampleAt = now;
    lastPlayerPlace = frame.player.position;
    hasLastPlace = true;
}

/* --- Playback ---------------------------------------------------------------------------------- */

Vec3 mix(const Vec3 &a, const Vec3 &b, float part) {
    return a + ((b - a) * part);
}

Shot mixShot(const Shot &a, const Shot &b, float part) {
    if (part <= 0.0F || !sameObject(a.object, b.object)) {
        return a;
    }
    if (part >= 1.0F) {
        return b;
    }
    Shot shot = a;
    shot.position = mix(a.position, b.position, part);
    shot.velocity = mix(a.velocity, b.velocity, part);
    shot.spin = mix(a.spin, b.spin, part);
    shot.health = a.health + static_cast<int32_t>(static_cast<float>(b.health - a.health) * part);
    const Vec3 forward = mix(a.forward, b.forward, part).normalized();
    Vec3 right = mix(a.right, b.right, part);
    right -= forward * right.dot(forward);
    right = right.normalized();
    if (forward.lengthSquared() > 0.5F && right.lengthSquared() > 0.5F) {
        shot.forward = forward;
        shot.right = right;
    }
    return shot;
}

/* The two snapshots around a moment, and how far between them it is. */
struct Around {
    const Frame *older;
    const Frame *newer;
    float part;
};

Around around(uint64_t at) {
    if (ringCount == 0) {
        return {nullptr, nullptr, 0.0F};
    }
    if (at <= frameAt(0).at || ringCount == 1) {
        return {&frameAt(0), &frameAt(0), 0.0F};
    }
    for (int32_t i = 1; i < ringCount; i++) {
        if (at <= frameAt(i).at) {
            const Frame &older = frameAt(i - 1);
            const Frame &newer = frameAt(i);
            const float part = newer.at > older.at
                                   ? static_cast<float>(at - older.at) / static_cast<float>(newer.at - older.at)
                                   : 0.0F;
            return {&older, &newer, part};
        }
    }
    return {&frameAt(ringCount - 1), &frameAt(ringCount - 1), 0.0F};
}

const Shot *findShot(const Frame &frame, uintptr_t object) {
    for (int32_t i = 0; i < frame.entityCount; i++) {
        if (sameObject(frame.entities[i].object, object)) {
            return &frame.entities[i];
        }
    }
    return nullptr;
}

bool isFrozen(uintptr_t object) {
    for (int32_t i = 0; i < frozenCount; i++) {
        if (sameObject(frozen[i].object, object)) {
            return true;
        }
    }
    return false;
}

bool isCarried(uintptr_t object) {
    for (int32_t i = 0; i < carriedCount; i++) {
        if (sameObject(carried[i].object, object)) {
            return true;
        }
    }
    return false;
}

/* Holding still is a different native per kind, as the Inspector page has it: a person
 * is frozen, a vehicle or object is held (FREEZE_ENTITY_POSITION, "also when somebody
 * drives it"). Freezing a vehicle with the person native does nothing the driver and
 * physics respect, which is how traffic kept driving forwards through the scrub. */
void holdEntity(const Entity &entity, uint8_t kind, bool on) {
    if (kind == static_cast<uint8_t>(EntityKind::Person)) {
        entity.setFrozen(on);
    } else {
        menu::natives::entityHold.call(entity, on);
    }
}

/* A vehicle with somebody in it. The player's own: transform only, never held or frozen,
 * or he is thrown out. Anybody else's traffic: held as well, or its driver drives it
 * forwards again between scrub frames. */
bool applyCarriedShot(const Shot &shot, bool hold, bool count = true) {
    const Entity entity(shot.handle);
    if (!entity) {
        goneLastFrame++;
        return false;
    }
    if (isFrozen(shot.object)) {
        holdEntity(entity, shot.kind, false);
    }
    if (!isCarried(shot.object) && carriedCount < ol::count(carried)) {
        carriedHeld[carriedCount] = hold;
        carried[carriedCount++] = {.handle = shot.handle, .object = shot.object};
    }
    if (hold) {
        menu::natives::entityHold.call(entity, true); /* every frame, as traffic freeze reapplies */
        entity.setVelocity({});
        entity.setSpin(Vec3{});
    }
    entity.setPosition(shot.position);
    entity.turnTo(shot.forward, shot.right);
    if (count) countApplied(shot.kind); else appliedLastFrame++;
    return true;
}

bool hasOccupants(const Frame &frame, uintptr_t vehicleObject) {
    for (int32_t i = 0; i < frame.occupantCount; i++) {
        if (sameObject(frame.occupants[i].vehicleObject, vehicleObject)) {
            return true;
        }
    }
    return false;
}

/* Puts one entity where its snapshot says, held still so physics and tasks do not fight it. */
bool applyShot(const Shot &shot, bool count = true) {
    const Entity entity(shot.handle);
    if (!entity) {
        goneLastFrame++;
        return false; /* gone since: nothing brings the same one back */
    }
    const bool firstHold = !isFrozen(shot.object);
    if (firstHold && frozenCount < ol::count(frozen)) {
        frozen[frozenCount++] = {.handle = shot.handle, .object = shot.object};
    }
    holdEntity(entity, shot.kind, true); /* every frame: the game forgets holds */
    if (shot.kind == static_cast<uint8_t>(EntityKind::Person) &&
        (firstHold || playbackFrames % 30 == 0)) {
        entity.asPerson().stop(); /* tasks restart; Leonida suspends the ped outright */
    }
    if (shot.kind == static_cast<uint8_t>(EntityKind::Person) && shot.health > 0 && entity.health() <= 0) {
        entity.asPerson().revive(); /* back past the moment they died */
        entity.asPerson().setHealth(shot.health);
    }
    entity.setPosition(shot.position);
    entity.turnTo(shot.forward, shot.right);
    entity.setVelocity({});
    entity.setSpin(Vec3{});
    if (count) countApplied(shot.kind); else appliedLastFrame++;
    return true;
}

bool seatedIn(const Frame &frame, uintptr_t personObject) {
    for (int32_t i = 0; i < frame.occupantCount; i++) {
        if (sameObject(frame.occupants[i].personObject, personObject)) {
            return true;
        }
    }
    return false;
}

void applyOccupants(const Around &where) {
    const Frame &frame = where.part < 0.5F ? *where.older : *where.newer;
    for (int32_t i = 0; i < frame.occupantCount; i++) {
        const Occupant &occupant = frame.occupants[i];
        const Person person(occupant.person);
        const Vehicle vehicle(occupant.vehicle);
        if (person && vehicle) {
            if (isFrozen(occupant.personObject)) {
                person.setFrozen(false); /* a frozen ped is ejected; the vehicle carries them */
            }
            if (!sameObject(person.vehicle().object(), occupant.vehicleObject) && warpFrames >= 12) {
                person.enter(vehicle, occupant.seat);
            }
        }
    }
}

void applyPlayer(const Player &player, const Around &where) {
    const Shot shot = mixShot(where.older->player, where.newer->player, where.part);
    const bool seated = where.older->vehicle.handle || where.newer->vehicle.handle;
    if (seated) {
        const Shot vehicle = where.older->vehicle.handle && where.newer->vehicle.handle
                                 ? mixShot(where.older->vehicle, where.newer->vehicle, where.part)
                                 : (where.older->vehicle.handle ? where.older->vehicle : where.newer->vehicle);
        applyCarriedShot(vehicle, false, false); /* own car: transform only, no hold/freeze, no ped touches */
        const Vehicle ride(vehicle.handle);
        seatRecorded = where.older->vehicle.handle ? where.older->seat : where.newer->seat;
        const bool inRide = ride && sameObject(player.vehicle().object(), vehicle.object);
        seatNow = inRide ? menu::natives::pedSeat.call<int32_t>(player) : 16;
        if (wasSeated && !inRide) {
            ejections++; /* thrown out mid-scrub: counted for the diagnostics row */
        }
        wasSeated = inRide;
        warpFrames++;
        if (ride && (!inRide || (seatRecorded != 16 && seatNow != seatRecorded)) && warpFrames >= 12) {
            warpFrames = 0;
            warpAttempts++;
            player.enter(ride, seatRecorded == 16 ? seats::driver : seatRecorded);
        }
        if (isFrozen(shot.object)) {
            player.setFrozen(false); /* never freeze the seated ped: the vehicle transform drives */
        }
    } else {
        if (player.vehicle()) {
            constexpr int32_t atOnce = 16;
            menu::natives::pedLeaveVehicle.call(player, 0, atOnce);
        }
        applyShot(shot, false);
    }
    /* The weapon they held then, put right now and then rather than every frame. */
    if (!seated && ++weaponFrames >= 12) {
        weaponFrames = 0;
        const Weapon wanted = where.part < 0.5F ? where.older->weapon : where.newer->weapon;
        if (wanted != Weapon::None && player.inventory().currentWeapon() != wanted &&
            player.inventory().hasWeapon(wanted)) {
            player.inventory().equip(wanted);
        }
    }
}

void applyPlayback(const Player &player) {
    const Around where = around(playAt);
    if (!where.older) {
        return;
    }
    playbackFrames++;
    appliedLastFrame = 0;
    appliedVehicles = 0;
    appliedPeople = 0;
    appliedObjects = 0;
    futureHeldLastFrame = 0;
    goneLastFrame = 0;
    for (int32_t i = 0; i < where.older->entityCount; i++) {
        const Shot &older = where.older->entities[i];
        if (sameObject(older.object, player.object()) || sameObject(older.object, where.older->vehicle.object) ||
            sameObject(older.object, where.newer->vehicle.object) ||
            seatedIn(*where.older, older.object) || seatedIn(*where.newer, older.object)) {
            continue; /* seated peds are carried by their vehicle; setting ped coords ejects them */
        }
        const Shot *newer = findShot(*where.newer, older.object);
        const Shot mixed = newer ? mixShot(older, *newer, where.part) : older;
        if (older.kind == static_cast<uint8_t>(EntityKind::Vehicle) &&
            (hasOccupants(*where.older, older.object) || hasOccupants(*where.newer, older.object))) {
            applyCarriedShot(mixed, true); /* traffic: held, or its driver drives it forwards */
        } else {
            applyShot(mixed);
        }
    }
    /* Entities that only exist later than the moment being shown (spawned during the
     * rewound-away seconds) are held where they were when the hold began, so the world
     * does not keep advancing around the player. Leonida removes future spawns; holding
     * is the honest native-only version, and letting go gives them back. */
    const Frame &newest = frameAt(ringCount - 1);
    for (int32_t i = 0; i < newest.entityCount; i++) {
        const Shot &shot = newest.entities[i];
        if (findShot(*where.older, shot.object) || sameObject(shot.object, player.object()) ||
            sameObject(shot.object, where.older->vehicle.object) ||
            sameObject(shot.object, where.newer->vehicle.object) || seatedIn(newest, shot.object)) {
            continue;
        }
        if (shot.kind == static_cast<uint8_t>(EntityKind::Vehicle) && hasOccupants(newest, shot.object)) {
            if (applyCarriedShot(shot, true)) {
                futureHeldLastFrame++;
            }
        } else if (applyShot(shot)) {
            futureHeldLastFrame++;
        }
    }
    applyOccupants(where);
    applyPlayer(player, where); /* last, so the final state each frame is seated */
}

/* Where the player was at a moment, for the trail marks. */
Vec3 playerPlaceAt(uint64_t at) {
    const Around where = around(at);
    if (!where.older) {
        return {};
    }
    const Shot &older = where.older->vehicle.handle ? where.older->vehicle : where.older->player;
    const Shot &newer = where.newer->vehicle.handle ? where.newer->vehicle : where.newer->player;
    return mix(older.position, newer.position, where.part);
}

uint32_t effectColor(float part) { /* 0 at the player, 1 at the far end of the trail */
    if (rewindEffect == 1) {        /* Sunset */
        return mixColors(0xFFC6FB, 0xFF6A3D, part);
    }
    if (rewindEffect == 2) { /* Minimal */
        return 0xB8C4CE;
    }
    return mixColors(0x3AFC54, 0x3D8BFF, part); /* Aurora */
}

void drawEffect() {
    if (rewindEffect >= 3 || rewindStrength <= 0) {
        return;
    }
    const float strength = static_cast<float>(clamp<int32_t>(rewindStrength, 0, 100)) / 100.0F;
    /* A wash of colour over the whole screen. drawBar is called directly for its alpha;
     * the screen_box helpers fix theirs at nearly solid. */
    const uint32_t color = effectColor(0.35F);
    const auto alpha = static_cast<uint32_t>(strength * (rewindEffect == 2 ? 36.0F : 72.0F));
    menu::natives::drawBar.call(-1, 0.5F, 0.5F, 1.0F, 1.0F, 0.0F, (color >> 16U) & 0xffU, (color >> 8U) & 0xffU,
                                color & 0xffU, alpha);
    if (rewindEffect < 2 && rewindTrail > 0) {
        const int32_t marks = clamp<int32_t>(rewindTrail, 0, 12);
        const uint64_t spacing = 140'000 + (36'000 * static_cast<uint64_t>(marks));
        ScreenPoint last;
        bool hasLast = findPoint(playerPlaceAt(playAt) + Vec3{.z = 1.0F}, last);
        for (int32_t i = 1; i <= marks; i++) {
            const uint64_t at = playAt + (spacing * static_cast<uint64_t>(i));
            if (ringCount == 0 || at > frameAt(ringCount - 1).at) {
                break;
            }
            ScreenPoint point;
            if (!findPoint(playerPlaceAt(at) + Vec3{.z = 1.0F}, point)) {
                hasLast = false;
                continue;
            }
            const float part = static_cast<float>(i) / static_cast<float>(marks);
            if (hasLast) {
                drawLine(last, point, effectColor(part), 3.0F + (5.0F * strength * (1.0F - part)));
            }
            drawDot(point, 10.0F + (26.0F * strength * (1.0F - part)), effectColor(part));
            last = point;
            hasLast = true;
        }
    }
    char text[48];
    TextWriter out(text);
    out.append("REWIND ");
    out.append(Decimal{speedFactor(), 1});
    out.append("x  -");
    const uint64_t newest = ringCount > 0 ? frameAt(ringCount - 1).at : playAt;
    out.append(Decimal{static_cast<float>(newest > playAt ? newest - playAt : 0) / 1'000'000.0F, 1});
    out.append("s");
    const TextBox box = {.x = 1320.0F, .y = 90.0F, .width = 1200.0F, .height = 60.0F, .align = Align::Center};
    const TextSpan spans[] = {{.text = text, .size = 40, .color = effectColor(0.0F)}};
    showOverlayText(box, spans);
}

void updateSound() {
    const bool wanted = rewinding && rewindSound && !tvCustom && !myMusicIsOn();
    if (wanted) {
        radioVolume.set(0.25F);
        reverseLoop.setOn(true);
        soundOn = true;
    } else if (soundOn) {
        radioVolume.reset();
        reverseLoop.setOn(false);
        soundOn = false;
    }
}

/* --- Letting go -------------------------------------------------------------------------------- */

/* The snapshot of one frozen entity at the moment reached, or nullptr. */
const Shot *shotAt(const Around &where, uintptr_t object, Shot &mixed) {
    if (sameObject(where.older->player.object, object)) {
        mixed = mixShot(where.older->player, where.newer->player, where.part);
        return &mixed;
    }
    if (sameObject(where.older->vehicle.object, object) && sameObject(where.newer->vehicle.object, object)) {
        mixed = mixShot(where.older->vehicle, where.newer->vehicle, where.part);
        return &mixed;
    }
    const Shot *older = findShot(*where.older, object);
    if (!older) {
        return nullptr;
    }
    const Shot *newer = findShot(*where.newer, object);
    mixed = newer ? mixShot(*older, *newer, where.part) : *older;
    return &mixed;
}

void endPlayback(const Player &player, uint64_t now) {
    if (!rewinding) {
        return;
    }
    const Around where = around(playAt);
    const Frame *near = where.older ? (where.part < 0.5F ? where.older : where.newer) : nullptr;
    if (player && near) {
        applyOccupants(where);
        const Shot shot = mixShot(where.older->player, where.newer->player, where.part);
        if (shot.health > 0 && shot.health != player.health() &&
            (player.health() == startHealth || player.health() <= 0)) {
            if (player.health() <= 0) {
                player.revive();
            }
            player.setHealth(shot.health);
        }
        if (near->wanted != player.wantedLevel() && player.wantedLevel() == startWanted) {
            player.setWantedLevel(clamp<int32_t>(near->wanted, 0, Player::mostStars));
        }
        if (near->weapon != Weapon::None && player.inventory().currentWeapon() != near->weapon &&
            player.inventory().hasWeapon(near->weapon)) {
            player.inventory().equip(near->weapon);
        }
        /* Ammo is only ever given back, never taken away. */
        if (near->ammoType != 0 && near->ammo > player.inventory().amountOf(static_cast<ItemId>(near->ammoType))) {
            menu::natives::pedSetAmmo.call(player, near->ammoType, near->ammo, 0);
        }
        for (int32_t i = 0; i < where.older->entityCount; i++) {
            const Shot &older = where.older->entities[i];
            const Entity entity(older.handle);
            if (entity && older.kind == static_cast<uint8_t>(EntityKind::Person) && older.health > 0 &&
                entity.health() != older.health) {
                if (entity.health() <= 0) {
                    entity.asPerson().revive();
                }
                entity.asPerson().setHealth(older.health);
            }
        }
    }
    if (near && near->vehicle.handle && player) {
        const Vehicle ride(near->vehicle.handle);
        if (ride && !sameObject(player.vehicle().object(), near->vehicle.object)) {
            player.enter(ride, near->seat);
        }
    }
    const bool seated = near && near->vehicle.handle && player && player.vehicle();
    for (int32_t i = 0; i < frozenCount; i++) {
        const Entity entity(frozen[i].handle);
        if (!entity) {
            continue;
        }
        holdEntity(entity, static_cast<uint8_t>(entity.kind()), false);
        entity.wake();
        Shot mixed;
        const Shot *shot = where.older ? shotAt(where, frozen[i].object, mixed) : nullptr;
        if (shot && !(seated && player && sameObject(frozen[i].object, player.object()))) {
            entity.setVelocity(shot->velocity);
            entity.setSpin(shot->spin);
        }
    }
    frozenCount = 0;
    for (int32_t i = 0; i < carriedCount; i++) {
        const Entity entity(carried[i].handle);
        if (!entity) {
            continue;
        }
        if (carriedHeld[i]) {
            menu::natives::entityHold.call(entity, false); /* traffic held during the scrub */
        }
        entity.wake();
        Shot mixed;
        const Shot *shot = where.older ? shotAt(where, carried[i].object, mixed) : nullptr;
        if (shot) {
            entity.setVelocity(shot->velocity);
            entity.setSpin(shot->spin);
        }
    }
    carriedCount = 0;
    /* Destructive, as Leonida: what came after the moment reached is thrown away, and the
     * kept history is moved up to now so recording carries on from there seamlessly. */
    if (ringCount > 0 && playAt < frameAt(ringCount - 1).at) {
        /* Dropping the newest snapshots means moving the head back: ringCount alone
         * drops the oldest instead, which collapsed the kept history to the single
         * newest (rewound-away) frame and left the diagnostics climbing from zero. */
        while (ringCount > 1 && frameAt(ringCount - 1).at > playAt) {
            ringHead = (ringHead + mostFrames - 1) % mostFrames;
            ringCount--;
        }
        const uint64_t shift = now > playAt ? now - playAt : 0;
        for (int32_t i = 0; i < ringCount; i++) {
            ring[(ringHead - ringCount + i + (2 * mostFrames)) % mostFrames].at += shift;
        }
        lastSampleAt = now;
        if (player) {
            lastPlayerPlace = player.position();
            hasLastPlace = true;
        }
    }
    rewinding = false;
    heldAtOldest = false;
    updateSound();
}

bool startPlayback(const Player &player) {
    if (tvCustom || myMusicIsOn()) {
        lastRefusal = "TV/music";
        return false;
    }
    if (historySpan() < leastHistory) {
        lastRefusal = "history";
        return false;
    }
    rewinding = true;
    heldAtOldest = false;
    ejections = 0;
    warpAttempts = 0;
    warpFrames = 12; /* a first warp, if one is needed, is not made to wait */
    wasSeated = false; /* seat diagnostics keep their live recorded values */
    playAt = frameAt(ringCount - 1).at;
    startHealth = player.health();
    startWanted = player.wantedLevel();
    weaponFrames = 12; /* put the weapon right at once */
    playbackFrames = 0;
    lastRefusal = "none";
    return true;
}

} // namespace

void rewindInit() {
    stopped = false;
    rewinding = false;
    heldAtOldest = false;
    frozenCount = 0;
    carriedCount = 0;
    trackedVehicles = 0;
    trackedPeople = 0;
    trackedObjects = 0;
    rawVehicles = 0;
    rawPeople = 0;
    rawObjects = 0;
    nearestVehicle = -1;
    nearestPerson = -1;
    skippedMission = 0;
    skippedNoHandle = 0;
    skippedIdentity = 0;
    truncatedCandidates = 0;
    appliedLastFrame = 0;
    appliedVehicles = 0;
    appliedPeople = 0;
    appliedObjects = 0;
    futureHeldLastFrame = 0;
    goneLastFrame = 0;
    playbackFrames = 0;
    oneButtonFor = 0;
    lastFrameAt = 0;
    soundOn = false;
    clearHistory("none");
}

void rewindStop() {
    stopped = true;
    if (rewinding) {
        endPlayback(Player::current(), clockMicroseconds());
    }
    if (soundOn) {
        radioVolume.reset();
        reverseLoop.setOn(false);
        soundOn = false;
    }
    clearHistory(nullptr);
}

void rewindFrame() {
    if (stopped) {
        return;
    }
    uint64_t now = clockMicroseconds();
    if (now == 0) { /* no clock: count frames instead */
        now = lastFrameAt + static_cast<uint64_t>(frameSeconds() * 1'000'000.0F);
    }
    if (lastFrameAt != 0 && now < lastFrameAt) {
        rebaseHistory(now);
    }
    const uint64_t gap = lastFrameAt != 0 && now > lastFrameAt ? now - lastFrameAt : 0;
    lastFrameAt = now;
    const Player player = Player::current();
    if (gap > longestGap) {
        if (rewinding) {
            endPlayback(player, now);
        }
        clearHistory("loading");
        return;
    }
    if (!areKnown(rewindNeeds)) {
        lastRefusal = "offsets";
        return;
    }
    if (!player) {
        if (rewinding) {
            endPlayback(player, now);
        }
        clearHistory("no-player");
        return;
    }
    if (!sameObject(player.object(), playerObject)) {
        if (rewinding) endPlayback(player, now);
        clearHistory(nullptr);
    }
    playerObject = player.object();
    if (!rewindOn) {
        if (rewinding) {
            endPlayback(player, now);
        }
        clearHistory(nullptr); /* switched off: no stale history to resume into */
        oneButtonFor = 0;
        return;
    }
    /* Recording carries on with the menu open. Pausing it there was the collapse: the
     * snapshots aged while Frank read the diagnostics, and the first snapshot after
     * closing was so much newer than the rest that trimming to 15 seconds threw all
     * but a frame or two away. Recording through also lets the diagnostics row climb
     * live to 15.0s. Only starting a rewind needs the menu closed. */
    const bool menuOpen = isMenuOpen();
    if (menuOpen && rewinding) {
        endPlayback(player, now);
    }

    const uint32_t held = menuOpen ? 0 : (padInput().held & combo);
    if (held == 0) {
        oneButtonFor = 0;
    } else if (held != combo && oneButtonFor >= 0) {
        oneButtonFor++;
    }
    const bool comboHeld = held == combo;

    if (rewinding) {
        if (!comboHeld || tvCustom || myMusicIsOn()) {
            endPlayback(player, now);
        } else {
            const uint64_t oldest = frameAt(0).at;
            const auto step = static_cast<uint64_t>(static_cast<float>(gap) * speedFactor());
            playAt = playAt > oldest + step ? playAt - step : oldest;
            heldAtOldest = playAt <= oldest;
            hideButtons(hideAll);
            World::slowDown(0.1F);
            applyPlayback(player);
            drawEffect();
            updateSound();
            return;
        }
    }

    if (comboHeld) {
        /* Both buttons together, and neither was down long on its own first: a lone L1 or
         * R1 doing its ordinary job must not turn into a rewind when the other joins late. */
        if (oneButtonFor < 0 || oneButtonFor > graceFrames) {
            lastRefusal = "button";
        } else if (startPlayback(player)) {
            hideButtons(hideAll);
            World::slowDown(0.1F);
            applyPlayback(player);
            drawEffect();
            updateSound();
            return;
        }
        /* Refused: recording carries on below, so the history stays fresh. */
    }

    if (ringCount == 0 || (now >= lastSampleAt && now - lastSampleAt >= sampleEvery)) {
        if (hasLastPlace && lastSampleAt != 0 && now > lastSampleAt) {
            /* Capped: after a hitch the game was frozen, not moving at full speed for
             * the whole gap, so a long gap must not license a teleport. */
            const float seconds = static_cast<float>(now - lastSampleAt) / 1'000'000.0F;
            const float allowed = 20.0F + (170.0F * (seconds < 0.5F ? seconds : 0.5F));
            if (player.position().distanceSquared(lastPlayerPlace) > allowed * allowed) {
                clearHistory("teleport");
            }
        }
        record(player, now);
    }
}

/* Two short rows: an Info value is right-aligned over the whole row with no shrinking,
 * so the old one-line diagnostics overlapped its own label. Each value here stays
 * under thirty characters, clear of the label. */
void rewindWriteDiag(TextWriter &out) {
    const uint64_t span = historySpan();
    const float seconds = static_cast<float>(span > mostHistory ? mostHistory : span) / 1'000'000.0F;
    out.append(Decimal{seconds, 1});
    out.append("s n");
    out.append(ringCount);
    out.append(" ");
    if (rewinding) {
        out.append(heldAtOldest ? "oldest" : "rew");
    } else if (!rewindOn) {
        out.append("off");
    } else {
        out.append("rec");
    }
    out.append(" v");
    out.append(trackedVehicles);
    out.append(" p");
    out.append(trackedPeople);
    out.append(" o");
    out.append(trackedObjects);
}

/* Raw nearby counts before the filters, with the collection-stage skips beside them:
 * i identity (player/ride object), t truncated (collector evictions, sort truncation
 * and keep/frame cap stops). The mission/no-handle skips are on the detail row. When
 * vehicles or people came back raw 0, their nearest in the whole list (metres, or -
 * for none) takes i/t's place so the row stays short; i/t are 0 then anyway, as
 * collectInto was never called for that kind. Counts are capped at 999, so even
 * rv108 rp106 ro501 i1 t999 stays under thirty characters. */
void rewindWriteRaw(TextWriter &out) {
    const auto capped = [](int32_t count) { return count > 999 ? 999 : count; };
    out.append("rv");
    out.append(capped(rawVehicles));
    out.append(" rp");
    out.append(capped(rawPeople));
    out.append(" ro");
    out.append(capped(rawObjects));
    if (rawVehicles == 0 || rawPeople == 0) {
        if (rawVehicles == 0) {
            out.append(" nv");
            if (nearestVehicle < 0) {
                out.append("-");
            } else {
                out.append(nearestVehicle);
            }
        }
        if (rawPeople == 0) {
            out.append(" np");
            if (nearestPerson < 0) {
                out.append("-");
            } else {
                out.append(nearestPerson);
            }
        }
        return;
    }
    out.append(" i");
    out.append(capped(skippedIdentity));
    out.append(" t");
    out.append(capped(truncatedCandidates));
}

void rewindWriteDetail(TextWriter &out) {
    out.append("a");
    out.append(appliedLastFrame);
    out.append(" m");
    out.append(skippedMission);
    out.append(" h");
    out.append(skippedNoHandle);
    out.append(" s");
    out.append(seatNow);
    out.append("/");
    out.append(seatRecorded);
    out.append(" f");
    out.append(futureHeldLastFrame);
    out.append(" g");
    out.append(goneLastFrame);
    out.append(" e");
    out.append(ejections);
    out.append(" w");
    out.append(warpAttempts);
    if (!(lastRefusal[0] == 'n' && lastRefusal[1] == 'o' && lastRefusal[2] == 'n')) {
        out.append(" !");
        out.append(lastRefusal);
    }
}

void rewindWriteApplied(TextWriter &out) {
    out.append("av"); out.append(appliedVehicles);
    out.append(" p"); out.append(appliedPeople);
    out.append(" o"); out.append(appliedObjects);
    out.append(" a"); out.append(appliedLastFrame);
}
