// What is on the card below /maps, and its deletion, on a folder of this computer.
#include "graphics/map/MapCard.h"
#include "storage/PosixStorage.h"
#include <cstdlib>
#include <doctest/doctest.h>
#include <string>
#include <unistd.h>

namespace
{

struct Card {
    char path[32] = "/tmp/mapcardXXXXXX";
    PosixStorage storage;
    Card() : storage(mkdtemp(path)) { storage.mount(); }
    ~Card() { (void)!system(("rm -rf " + std::string(path)).c_str()); }
    void put(const std::string &file, size_t bytes = 3)
    {
        storage.mkdir(file.substr(0, file.rfind('/')).c_str());
        auto f = storage.open(file.c_str(), OpenMode::Write);
        const std::string text(bytes, 'x');
        REQUIRE((f && f->write(text.data(), (uint32_t)text.size()) == (int32_t)bytes));
    }
    bool has(const char *file) { return storage.exists(file); }
    // runs the deletion to its end, a step at a time
    int clear(void)
    {
        int steps = 1;
        while (mapcard::step(storage, 0))
            REQUIRE(++steps < 20000);
        return steps;
    }
};

const mapcard::Set *named(const std::vector<mapcard::Set> &sets, const char *name)
{
    for (const mapcard::Set &s : sets)
        if (s.name == name)
            return &s;
    return nullptr;
}

} // namespace

TEST_CASE("Map card: what is there")
{
    Card card;
    card.put("/maps/m9/7/38/46.png");
    card.put("/maps/osm/.url");
    card.put("/maps/osm/3/1/1.png");
    card.put("/maps/barre/barre.jmv", 1000);
    card.put("/maps/topo/topo.pmtiles", 5000);
    card.put("/maps/contours/us-vt-contours.pmtiles", 10);
    card.put("/maps/contours/us-nh-contours.pmtiles", 20);
    card.put("/maps/openfreemap/cache/6/18/23.pbf");
    card.put("/maps/regions.json");
    const auto sets = mapcard::sets(card.storage, {"/maps/contours/us-vt-contours.pmtiles"});
    CHECK(sets.size() == 6);
    REQUIRE(named(sets, "m9"));
    CHECK(named(sets, "m9")->kind == "individual tiles");
    CHECK(named(sets, "m9")->style);
    CHECK(named(sets, "osm")->bytes == 0);
    CHECK(named(sets, "barre")->kind == "vector map");
    CHECK(named(sets, "barre")->bytes == 1000);
    CHECK(named(sets, "topo")->kind == "packed tiles");
    // of the contour lines only the file no region has
    REQUIRE(named(sets, "Contours"));
    CHECK(named(sets, "Contours")->paths == std::vector<std::string>{"/maps/contours/us-nh-contours.pmtiles"});
    CHECK_FALSE(named(sets, "Contours")->style);
    CHECK(named(sets, "OpenFreeMap")->paths == std::vector<std::string>{"/maps/openfreemap/cache"});
}

TEST_CASE("Map card: a set is gone at once, its files after it")
{
    Card card;
    for (int x = 0; x < 3; x++)
        for (int y = 0; y < 600; y++)
            card.put("/maps/m9/9/" + std::to_string(x) + "/" + std::to_string(y) + ".png", 1);
    card.put("/maps/osm/3/1/1.png");
    card.put("/geo/towns.bin");
    CHECK(mapcard::discard(card.storage, "/maps/m9"));
    CHECK_FALSE(card.has("/maps/m9"));
    CHECK(card.has("/.deleted/1/9/0/0.png"));
    card.clear();
    CHECK(mapcard::progress().files == 1800);
    CHECK_FALSE(mapcard::progress().failed);
    CHECK_FALSE(card.has(mapcard::c_trash));
    CHECK(card.has("/maps/osm/3/1/1.png"));
    CHECK(card.has("/geo/towns.bin"));
}

TEST_CASE("Map card: all maps, a second one while the first is deleted, and after a restart")
{
    Card card;
    card.put("/maps/a/1/1/1.png");
    card.put("/maps/regions.json");
    CHECK(mapcard::discard(card.storage, "/maps"));
    CHECK(card.has("/maps")); // empty, ready for the next one
    card.put("/maps/b/1/1/1.png");
    mapcard::step(card.storage, 0);
    CHECK(mapcard::discard(card.storage, "/maps/b"));
    CHECK(mapcard::resume(card.storage)); // as after a restart: from what the card says
    card.clear();
    CHECK_FALSE(card.has(mapcard::c_trash));
    CHECK(mapcard::sets(card.storage, {}).empty());
    CHECK_FALSE(mapcard::resume(card.storage));
}

TEST_CASE("Map card: nothing outside of the maps")
{
    Card card;
    card.put("/geo/towns.bin");
    card.put("/maps/a/1.png");
    for (const char *path : {"/", "/geo", "/geo/towns.bin", "/maps/../geo", "/maps/", "/mapsx", "", "/maps/none"})
        CHECK_FALSE(mapcard::discard(card.storage, path));
    CHECK(card.has("/geo/towns.bin"));
    // by hand another folder too, but never the card or what is being deleted
    CHECK_FALSE(mapcard::discard(card.storage, "/", true));
    CHECK_FALSE(mapcard::discard(card.storage, "/geo/../maps", true));
    card.put("/old/notes/a.txt");
    CHECK(mapcard::discard(card.storage, "/old", true));
    CHECK_FALSE(card.has("/old"));
    CHECK_FALSE(mapcard::discard(card.storage, "/.deleted/1", true));
    card.clear();
    // a link is taken away, what it leads to stays
    REQUIRE(symlink((std::string(card.path) + "/geo").c_str(), (std::string(card.path) + "/maps/linked").c_str()) == 0);
    REQUIRE(symlink((std::string(card.path) + "/geo").c_str(), (std::string(card.path) + "/maps/a/inner").c_str()) == 0);
    CHECK(mapcard::discard(card.storage, "/maps"));
    card.clear();
    CHECK_FALSE(card.has(mapcard::c_trash));
    CHECK(card.has("/geo/towns.bin"));
}
