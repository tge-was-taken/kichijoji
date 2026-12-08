// Sweep runs of the PS1 driver (.agents/port/driver): the driver's tables from the catalog, the id lists the lane
// runner (tools/driver.cs) boots once each, coverage per sweep and the functions no run entered.
using System.Text;
using System.Text.RegularExpressions;

if (args.Length < 1) return PrintUsage();
return args[0] switch
{
    "header" when args.Length == 4 => WriteHeader(args[1], args[2], args[3]),
    "paths" when args.Length == 3 => WritePaths(args[1], args[2]),
    "callers" when args.Length == 4 => WriteCallers(args[1], args[2], args[3]),
    "talks" when args.Length == 3 => WriteTalks(args[1], args[2]),
    "ids" when args.Length == 3 => WriteIds(args[1], args[2]),
    "entries" when args.Length == 3 => WriteEntries(args[1], args[2]),
    "coverage" when args.Length >= 4 => WriteCoverage(args[1], args[2], args[3..]),
    _ => PrintUsage(),
};

static int PrintUsage()
{
    Console.Error.WriteLine("""
        usage: sweep header CATALOG_DIR CALLERS.tsv OUT.h
               sweep paths CATALOG_DIR OUT.tsv     (boss event paths: bits, answers, other conditions)
               sweep callers CATALOG_DIR CALLERS.tsv OUT.tsv (the event caller paths of event_callers.tsv)
               sweep talks CATALOG_DIR OUT.tsv     (per battle talk procedure: the talks that reach it, the talk item's setup)
               sweep ids KIND CATALOG_DIR          (KIND warp, event, talk, boss, map2d, camp, sysmenu, menu, shop, rag, branch, rooms, battle, campitem, battleitem; one id per line)
               sweep entries CATALOG_DIR OUT.tsv   (per event procedure: map events that start it, referrers)
               sweep coverage NAMES.tsv OUT_PREFIX SWEEP=RUNS_DIR...
        header writes the driver's tables: warps (maps.tsv rows), 2D entrances and dungeon map per place, bosses.
        coverage reads RUNS_DIR/<id>/named.tsv (ps1trace join) and writes OUT_PREFIX_summary.tsv (functions per
        sweep, new over the earlier sweeps), OUT_PREFIX_funcs.tsv (function, sweeps, ids per sweep) and
        OUT_PREFIX_never.tsv (TEXT and overlay functions no run entered, default_name 1 for sub_ names).
        """);
    return 2;
}

static List<Dictionary<string, string>> ReadTsv(string path)
{
    var lines = File.ReadAllLines(path);
    var head = lines[0].Split('\t');
    var rows = new List<Dictionary<string, string>>();
    foreach (var line in lines.Skip(1))
    {
        if (line.Length == 0) continue;
        var f = line.Split('\t');
        var row = new Dictionary<string, string>();
        for (int i = 0; i < head.Length; i++)
            row[head[i]] = i < f.Length ? f[i] : "";
        rows.Add(row);
    }
    return rows;
}

static int Int(string s) => int.Parse(s);

// The BossParty of each boss.
static Func<Boss, BossPath, BossParty> LoadBossParties(string dir)
{
    var demons = ReadTsv(Path.Combine(dir, "demons.tsv"));
    // Rows past the stat table (race only) have no level.
    var level = demons.Where(r => r["level"] != "").ToDictionary(r => Int(r["id"]), r => Int(r["level"]));
    var race = demons.ToDictionary(r => Int(r["id"]), r => Int(r["race"]));
    // Ally races: those fusion gives (a race result, or the race of a demon result).
    var allyRaces = ReadTsv(Path.Combine(dir, "fusion.tsv")).SelectMany(r =>
            Regex.Matches(r["result"], @"race (\d+)").Select(m => Int(m.Groups[1].Value))
                .Concat(Regex.Matches(r["result"], @"demon (\d+)").Select(m => race[Int(m.Groups[1].Value)])))
        .ToHashSet();
    var allies = demons.Where(r => Int(r["id"]) < 255 && level.ContainsKey(Int(r["id"])) && allyRaces.Contains(Int(r["race"])))
        .Select(r => Int(r["id"])).ToList();
    var items = ReadTsv(Path.Combine(dir, "items.tsv")).ToDictionary(r => Int(r["id"]));
    var sold = ReadTsv(Path.Combine(dir, "shops.tsv"))
        .SelectMany(r => r["stock_ids"].Split(',', StringSplitOptions.RemoveEmptyEntries)).Select(Int).ToHashSet();
    var battles = ReadTsv(Path.Combine(dir, "event_battles.tsv"));
    var bossRows = ReadTsv(Path.Combine(dir, "bosses.tsv")).ToDictionary(r => Int(r["id"]));
    int Record(int item, int b) => Convert.ToInt32(items[item]["record"].Substring(2 * b, 2), 16);
    int LevelOf(string id) => id == "" ? 0 : level.GetValueOrDefault(Int(id));
    return (boss, path) =>
    {
        if (!BossParties.Ids.Contains(boss.Id))
            return BossParties.None;
        var trail = path.Trail.Split(' ', StringSplitOptions.RemoveEmptyEntries).ToHashSet();
        var b = bossRows[boss.Id];
        int hero = new[] { LevelOf(b["demon"]), LevelOf(b["demon2"]) }
            .Concat(battles.Where(r => Int(r["file"]) == boss.File && trail.Contains(r["pc"]))
                .SelectMany(r => new[] { LevelOf(r["demon"]), LevelOf(r["demon2"]) }))
            .Max();
        var ranked = allies.Where(d => level[d] <= hero).OrderByDescending(d => level[d]).ThenBy(d => d).ToList();
        var party = ranked.Take(BossParties.DemonCount).ToArray();
        var stock = ranked.Skip(BossParties.DemonCount).Take(BossParties.StockCount).ToList();
        stock.AddRange(Enumerable.Repeat(-1, BossParties.StockCount - stock.Count));
        // A new game's hero is neutral; DAChrAlignTypeGet: high byte below 0x70 type 0, below 0x90 type 1, else 2.
        int high = path.Align != 0 ? path.Align >> 8 : 0x80;
        int alignBit = 1 << (high < 0x70 ? 0 : high < 0x90 ? 1 : 2);
        var equip = BossParties.SlotKinds.Select(kind => sold
            .Where(i => items[i]["kind(by name range, unverified)"] == kind && (Record(i, 0) & BossParties.HeroBit) != 0 &&
                (Record(i, 0) & alignBit) != 0)
            .OrderByDescending(i => Record(i, 1)).ThenBy(i => i).DefaultIfEmpty(-1).First()).ToArray();
        return new(hero, party, [.. stock], equip);
    };
}

// Per status that stops a member acting (BtCondChek) and is not death: the cheapest shop item whose skill (record byte
// 2) cures it (a recovery skill's status bits; an attack skill's are those it inflicts), as a player buys it for a boss.
static List<(int Status, int Item, int Price)> LoadCures(string dir)
{
    var skills = ReadTsv(Path.Combine(dir, "skills.tsv")).Where(r => r["status"] != "" && r["type"] == BossParties.RecoverySkillType)
        .Select(r => (Id: Int(r["id"]), Status: Convert.ToInt32(r["status"], 16))).ToList();
    var items = ReadTsv(Path.Combine(dir, "items.tsv"))
        .Where(r => r["kind(by name range, unverified)"] == "use" && r["record"].Length == 8).ToList();
    var price = new Dictionary<int, int>();
    foreach (var shop in ReadTsv(Path.Combine(dir, "shops.tsv")))
    {
        var ids = shop["stock_ids"].Split(',', StringSplitOptions.RemoveEmptyEntries).Select(Int).ToArray();
        var prices = shop["buy_prices"].Split(',', StringSplitOptions.RemoveEmptyEntries).Select(Int).ToArray();
        for (int i = 0; i < ids.Length && i < prices.Length; i++)
            price[ids[i]] = Math.Min(price.GetValueOrDefault(ids[i], int.MaxValue), prices[i]);
    }
    var cures = new List<(int, int, int)>();
    for (int bit = 1; bit < 0x10000; bit <<= 1)
    {
        if ((bit & BossParties.DisabledStatus) == 0 || (bit & BossParties.DeadStatus) != 0) continue;
        var cure = items.Where(r => price.ContainsKey(Int(r["id"])) &&
                skills.Any(k => k.Id == Convert.ToInt32(r["record"].Substring(4, 2), 16) && (k.Status & bit) != 0))
            .Select(r => Int(r["id"])).OrderBy(i => price[i]).ThenBy(i => i).DefaultIfEmpty(-1).First();
        if (cure >= 0) cures.Add((bit, cure, price[cure]));
    }
    return cures;
}

// Dungeon map (location +0x14) per place (tile id): the map the warp tables give for arrivals on that tile. Tiles
// 35, 130 and 131 have two (dngGetMapId picks by rectangle); the first row wins.
static Dictionary<int, int> PlaceMaps(List<Dictionary<string, string>> maps)
{
    var map = new Dictionary<int, int>();
    foreach (var r in maps)
        if (r["scene"] == "1" && r["tile"] != "")
            map.TryAdd(Int(r["tile"]), Int(r["map"]));
    // No warp or event map change leads into Vajradhatu (tile 29); area id 10 is the one no warp uses, and its BGM
    // (dngGetMapBgm_tbl 10) is the other realms' (maps 2, 18, 24, 25). Inferred, checked only by a loaded field.
    map.TryAdd(29, 10);
    return map;
}

// 2D map entrance per place: the dungeon link whose 2D arrival is next to the 2D warp tile into the place, else the
// warp tile itself (direction 0).
static Dictionary<int, (int x, int y, int dir, int link)> Place2D(List<Dictionary<string, string>> maps)
{
    var links = maps.Where(r => r["kind"] == "dng_link" && r["scene"] == "0").ToList();
    var result = new Dictionary<int, (int, int, int, int)>();
    foreach (var w in maps.Where(r => r["kind"] == "m2d_warp" && r["tile"] != ""))
    {
        int place = Int(w["tile"]), wx = Int(w["from_x"]), wy = Int(w["from_y"]);
        if (result.ContainsKey(place)) continue;
        var near = links.Where(l => Math.Abs(Int(l["x"]) - wx) <= 1 && Math.Abs(Int(l["y"]) - wy) <= 1)
            .OrderBy(l => Math.Abs(Int(l["x"]) - wx) + Math.Abs(Int(l["y"]) - wy)).FirstOrDefault();
        result[place] = near != null ? (Int(near["x"]), Int(near["y"]), Int(near["dir"]), Int(near["id"])) : (wx, wy, 0, -1);
    }
    return result;
}

// Per boss: the first map trigger with a known location (else another trigger's) from whose procedure a path reaches the fight (the
// trigger's procedure as the field starts it, dngEventStartProc); else the set procedure at the first trigger's location.
static List<(Boss Boss, BossPath Path)> BossPaths(string dir)
{
    var placeMaps = PlaceMaps(ReadTsv(Path.Combine(dir, "maps.tsv")));
    var events = ReadTsv(Path.Combine(dir, "map_events.tsv"));
    var scripts = LoadScripts(dir);
    var list = new List<(Boss, BossPath)>();
    foreach (var b in ReadTsv(Path.Combine(dir, "bosses.tsv")))
    {
        int file = Int(b["file"]);
        var setAt = b["set_at(proc:pc)"].Split(':');
        int setProc = Int(setAt[0]), setPc = Convert.ToInt32(setAt[1], 16), fightPc = Convert.ToInt32(b["pc"], 16);
        var triggers = new List<(int proc, int scene, int map, int x, int y, int dir)>();
        var unplaced = new List<int>();
        foreach (var trig in b["map_triggers(entry: kind scene x y)"].Split(';'))
        {
            var parts = trig.Split(new[] { ':', ' ' }, StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length < 5) continue;
            string kind = parts[1];
            int s = Int(parts[2]), tx = Int(parts[3]), ty = Int(parts[4]), entry = Int(parts[0]);
            var ev = events.FirstOrDefault(e => e["kind"] == kind && e["x"] == parts[3] && e["y"] == parts[4] &&
                e["file"] == b["file"] && Int(e["proc"]) == entry);
            if (s == 0)
                triggers.Add((entry, 0, 0, tx, ty, 0));
            else if (ev != null && ev["tile"] != "" && placeMaps.TryGetValue(Int(ev["tile"]), out int m))
                triggers.Add((entry, 1, m, tx, ty, ev["facing"] != "" ? 2 * Int(ev["facing"]) : 0));
            else
                unplaced.Add(entry);
        }
        // A trigger on a tile with no known map runs at the first placed trigger's location.
        if (triggers.Count > 0)
            foreach (int entry in unplaced) triggers.Add(triggers[0] with { proc = entry });
        var script = scripts[file];
        var best = triggers.Select(t => (t, path: PathSolver.Solve(script, t.proc, setPc, fightPc))).FirstOrDefault(x => x.path.Found);
        // No trigger reaches the fight with what the driver can set (a partner the path removes is needed later):
        // the procedure that sets the enemy, at the first trigger's location.
        if (best.path == null)
        {
            var t = triggers.Count > 0 ? triggers[0] with { proc = setProc } : (setProc, 255, 0, 0, 0, 0);
            best = (t, PathSolver.Solve(script, setProc, setPc, fightPc));
        }
        var (proc, scene, map, x, y, d) = best.t;
        list.Add((new Boss(Int(b["id"]), file, proc, scene, map, x, y, d, b["name"], setPc, fightPc, Int(b["demon"])), best.path));
    }
    return list;
}

static int WriteHeader(string dir, string callersPath, string outPath)
{
    var maps = ReadTsv(Path.Combine(dir, "maps.tsv"));
    var placeMaps = PlaceMaps(maps);
    var place2d = Place2D(maps);
    int places = ReadTsv(Path.Combine(dir, "places.tsv")).Count;
    var sb = new StringBuilder();
    sb.Append("/* Generated by sweep header from the catalog. Do not edit. */\n");
    sb.Append("#ifndef CATALOG_TABLES_H\n#define CATALOG_TABLES_H\n\n");
    sb.Append("/* maps.tsv rows: arrival scene, map, x, y, dir and dungeon entry (0 walk, 6 event map change). */\n");
    sb.Append("typedef struct {\n\tu8 scene, map, x, y, dir, entry;\n} drvWarp_t;\n");
    sb.Append($"#define WARP_COUNT {maps.Count}\n");
    sb.Append("static const drvWarp_t drvWarps[WARP_COUNT] = {\n");
    foreach (var r in maps)
    {
        int scene = Int(r["scene"]);
        int entry = r["kind"] == "script" && scene == 1 ? 6 : 0;
        sb.Append($"\t{{{scene}, {Int(r["map"])}, {Int(r["x"])}, {Int(r["y"])}, {Int(r["dir"])}, {entry}}}, /* {r["id"]} {r["kind"]} {r["place"]} */\n");
    }
    sb.Append("};\n\n");
    sb.Append("/* 2D map arrival outside each place (a dungeon link next to the 2D warp tile into it); valid 0 none, 1 link,\n   2 the warp tile itself. Dungeon map per place: the map warps to that tile give, 0xFF none. */\n");
    sb.Append("typedef struct {\n\tu8 x, y, dir, valid;\n} drvPlace2D_t;\n");
    sb.Append($"#define PLACE_TABLE_COUNT {places}\n");
    sb.Append("static const drvPlace2D_t drvPlace2D[PLACE_TABLE_COUNT] = {\n");
    for (int p = 0; p < places; p++)
        sb.Append(place2d.TryGetValue(p, out var e) ? $"\t{{{e.x}, {e.y}, {e.dir}, {(e.link >= 0 ? 1 : 2)}}},\n" : "\t{0, 0, 0, 0},\n");
    sb.Append("};\n");
    sb.Append("static const u8 drvPlaceMap[PLACE_TABLE_COUNT] = {");
    for (int p = 0; p < places; p++)
        sb.Append((p % 16 == 0 ? "\n\t" : " ") + (placeMaps.TryGetValue(p, out int m) ? m : 255) + ",");
    sb.Append("\n};\n\n");
    var triggers = Rooms.GetTriggers(ReadTsv(Path.Combine(dir, "map_events.tsv")), placeMaps);
    sb.Append("/* map_events.tsv dungeon rows: map, cell and kind (0 step, 1 sign, 2 message, 3 dir, 4 room). */\n");
    sb.Append("typedef struct {\n\tu8 map, x, y, kind;\n} drvTrigger_t;\n");
    sb.Append($"#define TRIGGER_COUNT {triggers.Count}\n");
    sb.Append($"static const drvTrigger_t drvTriggers[{Math.Max(1, triggers.Count)}] = {{");
    for (int k = 0; k < triggers.Count; k++)
        sb.Append((k % 8 == 0 ? "\n\t" : " ") + $"{{{triggers[k].Map}, {triggers[k].X}, {triggers[k].Y}, {triggers[k].Kind}}},");
    sb.Append("\n};\n\n");
    var bosses = BossPaths(dir);
    var scripts = LoadScripts(dir);
    var referrers = EventEntries.FindReferrers(scripts);
    var own = MapEventLocations(dir, placeMaps);
    var locations = EventEntries.FindLocations(own, referrers);
    var callers = EventEntries.FindCallers(scripts, referrers, own, ReadCallerIds(callersPath));
    var bitList = new List<int>();
    string FormatStock(IReadOnlyList<int> stock) =>
        string.Join(", ", stock.Concat(Enumerable.Repeat(-1, PathSolver.StockMax - stock.Count)));
    string FormatPath(BossPath p)
    {
        int from = bitList.Count;
        bitList.AddRange(p.Bits.Select(k => k.Key | (k.Value ? 0x8000 : 0)));
        return $"{{{p.Fights}, {p.Partners}, {p.Returns}, {p.Level}, {(p.Room ? 1 : 0)}, {{{FormatStock(p.Stock)}}}, {p.Item}, 0x{p.Align:X}, {from}, {bitList.Count - from}, \"{p.Answers}\", \"{p.Rolls}\"}}";
    }
    var findParty = LoadBossParties(dir);
    string FormatParty(BossParty p) => $"{{{p.Level}, {{{string.Join(", ", p.Demons)}}}, {{{string.Join(", ", p.Stock)}}}, " +
        $"{{{string.Join(", ", p.Equip)}}}}}";
    var bossRows = bosses.Select(x => $"\t{{{x.Boss.File}, {x.Boss.Proc}, {x.Boss.Scene}, {x.Boss.Map}, {x.Boss.X}, {x.Boss.Y}, {x.Boss.Dir}, " +
        $"{(x.Path.Found ? 1 : 0)}, {x.Boss.Demon}, {FormatPath(x.Path)}, {FormatParty(findParty(x.Boss, x.Path))}}}, /* {x.Boss.Id} {x.Boss.Name}" +
        $"{(x.Path.Other.Count > 0 ? "; " + string.Join(',', x.Path.Other) : "")} */\n").ToList();
    var branchRows = Branches.GetSetups(scripts).Select(b => $"\t{{{b.File}, {b.Proc}, {FormatPath(b.Path!)}}}," +
        $"{(b.Path!.Other.Count > 0 ? " /* " + string.Join(',', b.Path.Other) + " */" : "")}\n").ToList();
    var callerRows = callers.Select(c => $"\t{{{c.File}, {c.StartFile}, {c.Proc}, {c.Start}, 0x{c.PcStart:X4}, 0x{c.PcEnd:X4}, 0x{c.PcTarget:X4}, {(c.Battle ? 1 : 0)}, " +
        $"{FormatPath(c.Path)}}},{(c.Path.Other.Count > 0 ? " /* " + string.Join(',', c.Path.Other) + " */" : "")}\n").ToList();
    sb.Append("/* `sweep paths`: what a path from a new game needs to get from the procedure the field starts to its target (a boss\n" +
        "   fight, a procedure that needs its caller): fights won before it, partners to join (bit per character 1-3), battle\n" +
        "   returns it falls through (a round of a battle the event started ends with both sides standing), hero level it\n" +
        "   needs (0 keep), a free COMP stock record (code_t_09nmax), demons to have in the COMP stock and item to carry (-1\n" +
        "   none), hero alignment to set (0 keep),\n" +
        "   event bits before the start (drvPathBits[bits..bits+bitCount): bit | PATH_BIT_ON), answers per\n" +
        "   window in order ('y', 'n', choice digit) and random rolls in order ('j' jump, 'f' fall through). */\n");
    sb.Append($"#define PATH_STOCK {PathSolver.StockMax}\n");
    sb.Append("typedef struct {\n\tu8 fights, partners, returns, level, room;\n\ts16 stock[PATH_STOCK], item;\n\tu16 align, bits, bitCount;\n\tconst char *answers;\n\tconst char *rolls;\n} drvPath_t;\n");
    sb.Append("#define PATH_BIT_ON 0x8000\n");
    sb.Append($"static const u16 drvPathBits[{Math.Max(1, bitList.Count)}] = {{");
    for (int k = 0; k < bitList.Count; k++) sb.Append((k % 12 == 0 ? "\n\t" : " ") + $"0x{bitList[k]:X4},");
    sb.Append("\n};\n\n");
    sb.Append("/* The party a player brings to a boss (sweep BossParties): hero level (0: the default boss party), ally demons, the\n" +
        "   COMP stock (-1 none) and the item per equipment slot (-1 keep). */\n");
    sb.Append($"#define BOSS_PARTY_DEMONS {BossParties.DemonCount}\n");
    sb.Append($"#define BOSS_PARTY_STOCK {BossParties.StockCount}\n");
    sb.Append($"typedef struct {{\n\tu8 level;\n\tu16 demons[BOSS_PARTY_DEMONS];\n\ts16 stock[BOSS_PARTY_STOCK];\n" +
        $"\ts16 equip[{BossParties.SlotKinds.Length}];\n}} drvBossParty_t;\n");
    var cures = LoadCures(dir);
    sb.Append("/* The cure items the boss party buys, BOSS_CURE_COUNT each (sweep LoadCures): per status bit that stops a member\n" +
        "   acting, the cheapest shop item that cures it, and its price. */\n");
    sb.Append($"#define BOSS_CURE_COUNT {BossParties.CureCount}\n");
    sb.Append("typedef struct {\n\tu16 status, item;\n\ts32 price;\n} drvCure_t;\n");
    sb.Append($"#define CURE_COUNT {cures.Count}\n");
    sb.Append($"static const drvCure_t drvCures[CURE_COUNT] = {{{string.Join(",", cures.Select(c => $"{{0x{c.Status:X4}, {c.Item}, {c.Price}}}"))}}};\n");
    sb.Append("/* bosses.tsv: event file and the trigger procedure the field starts, its location (scene 0xFF: none known), the\n" +
        "   boss demon (enemy group 0 of its fight), the path to the fight and the party. found 0: no path from the trigger\n" +
        "   (the driver runs it as is). */\n");
    sb.Append("typedef struct {\n\tu8 file, proc, scene, map, x, y, dir, found;\n\tu16 demon;\n\tdrvPath_t path;\n\tdrvBossParty_t party;\n} drvBoss_t;\n");
    sb.Append($"#define BOSS_TABLE_COUNT {bosses.Count}\n");
    sb.Append("static const drvBoss_t drvBosses[BOSS_TABLE_COUNT] = {\n");
    foreach (var r in bossRows) sb.Append(r);
    sb.Append("};\n\n");
    var overlays = EventOverlays.Find(scripts);
    sb.Append("/* Event procedures whose commands call into an overlay other than the battle overlay before any load overlay\n" +
        "   command (event_disasm.tsv): the event item loads it in place of the battle overlay. */\n");
    sb.Append("typedef struct {\n\tu8 file, overlay;\n\tu16 proc;\n} drvEventOverlay_t;\n");
    sb.Append($"#define EVENT_OVERLAY_COUNT {overlays.Count}\n");
    sb.Append($"static const drvEventOverlay_t drvEventOverlays[{Math.Max(1, overlays.Count)}] = {{\n");
    foreach (var ((file, proc), ovl) in overlays) sb.Append($"\t{{{file}, {ovl}, {proc}}},\n");
    sb.Append("};\n\n");
    sb.Append("/* Where the field starts each event procedure (map_events.tsv), else where a procedure that leads into it starts\n" +
        "   (`sweep entries`): the event item runs it there in place of the script's location. */\n");
    sb.Append("typedef struct {\n\tu8 file, scene, map, x, y, dir, background;\n\tu16 proc;\n} drvEventLocation_t;\n");
    sb.Append($"#define EVENT_LOCATION_COUNT {locations.Count}\n");
    sb.Append($"static const drvEventLocation_t drvEventLocations[{Math.Max(1, locations.Count)}] = {{\n");
    foreach (var ((file, proc), l) in locations) sb.Append($"\t{{{file}, {l.Scene}, {l.Map}, {l.X}, {l.Y}, {l.Dir}, {l.Background}, {proc}}},\n");
    sb.Append("};\n\n/* Procedures that need the state their caller sets up (scripts/sweeps/event_callers.tsv): the event item starts the\n" +
        "   nearest procedure the field starts with a path to it, else the first procedure of the caller chain that needs\n" +
        "   none or one that calls it from another file (62), and reports when the event pc first enters the procedure's code\n" +
        "   [pcStart, pcEnd). pcTarget: the command in it the path leads to (pcStart for the procedure itself); the item runs\n" +
        "   until the event passes it. battle: the procedure starts or resumes a battle (55). */\n");
    sb.Append("typedef struct {\n\tu8 file, startFile;\n\tu16 proc, start, pcStart, pcEnd, pcTarget;\n\tu8 battle;\n\tdrvPath_t path;\n} drvEventCaller_t;\n");
    sb.Append($"#define EVENT_CALLER_COUNT {callers.Count}\n");
    sb.Append($"static const drvEventCaller_t drvEventCallers[{Math.Max(1, callers.Count)}] = {{\n");
    foreach (var r in callerRows) sb.Append(r);
    sb.Append("};\n\n");
    sb.Append("/* Branch ids (`sweep ids branch`) of field files whose window needs more than a new game gives: the path from the\n" +
        "   procedure's start to the window; path.answers are the answers before it. */\n");
    sb.Append("typedef struct {\n\tu8 file;\n\tu16 proc;\n\tdrvPath_t path;\n} drvBranch_t;\n");
    sb.Append($"#define BRANCH_COUNT {branchRows.Count}\n");
    sb.Append($"static const drvBranch_t drvBranches[{Math.Max(1, branchRows.Count)}] = {{\n");
    foreach (var r in branchRows) sb.Append(r);
    sb.Append("};\n\n");
    var (talkSetups, talks) = FindTalks(dir, scripts);
    sb.Append("/* Battle talks (`sweep talks`): the talk code (the demon's, plus 0x50 as code_b_zoku adds for a hero below its\n" +
        "   level) and type (code_b_saki's argument) of a talk from 40:0 that reaches the procedure, the demon (talk target),\n" +
        "   the hero level, and the dungeon location whose encounter row holds the demon at entry ROLL (D1EncEnmGet). */\n");
    sb.Append("typedef struct {\n\tu8 type, roll, level, map, x, y, dir;\n\tu16 demon, code;\n} drvTalkSetup_t;\n");
    sb.Append($"#define TALK_SETUP_COUNT {talkSetups.Count}\n");
    sb.Append($"static const drvTalkSetup_t drvTalkSetups[{Math.Max(1, talkSetups.Count)}] = {{\n");
    foreach (var t in talkSetups)
        sb.Append($"\t{{{t.Type}, {t.Roll}, {t.Level}, {t.Map}, {t.X}, {t.Y}, {t.Dir}, {t.Demon}, 0x{t.Code:X2}}}, /* row {t.Row} */\n");
    sb.Append("};\n");
    sb.Append("typedef struct {\n\tu8 file, setup;\n\tu16 proc;\n} drvTalk_t;\n");
    sb.Append($"#define TALK_COUNT {talks.Count}\n");
    sb.Append($"static const drvTalk_t drvTalks[{Math.Max(1, talks.Count)}] = {{");
    int n = 0;
    foreach (var ((file, proc), k) in talks) sb.Append((n++ % 8 == 0 ? "\n\t" : " ") + $"{{{file}, {k}, {proc}}},");
    sb.Append("\n};\n\n#endif\n");
    File.WriteAllText(outPath, sb.ToString());
    Console.WriteLine(string.Join(", ", overlays.GroupBy(o => o.Value).OrderBy(g => g.Key).Select(g => $"overlay {g.Key}: {g.Count()} procedures")));
    Console.WriteLine($"{locations.Count} event locations, {callers.Count} event callers, {talks.Count} talks ({talkSetups.Count} setups)");
    Console.WriteLine($"{maps.Count} warps, {place2d.Count} 2D places, {placeMaps.Count} dungeon places, {bosses.Count} bosses ({bosses.Count(b => b.Boss.Scene == 255)} without location, {bosses.Count(b => !b.Path.Found)} without path)");
    return 0;
}

// The first map event with a known map that starts each event procedure (signs name no procedure).
static Dictionary<(int, int), EventEntries.Location> MapEventLocations(string dir, Dictionary<int, int> placeMaps)
{
    var own = new Dictionary<(int, int), EventEntries.Location>();
    foreach (var e in ReadTsv(Path.Combine(dir, "map_events.tsv")))
    {
        var key = (Int(e["file"]), Int(e["proc"]));
        if (e["kind"] == "dng_sign" || own.ContainsKey(key)) continue;
        if (e["kind"] == "m2d_entry")
            own[key] = new(0, 0, Int(e["x"]), Int(e["y"]), 0, e["note"] == "bg0" ? 0 : 1);
        else if (e["tile"] != "" && placeMaps.TryGetValue(Int(e["tile"]), out int m))
            own[key] = new(1, m, Int(e["x"]), Int(e["y"]), e["facing"] != "" ? 2 * Int(e["facing"]) : 0, 0);
    }
    return own;
}

static int WriteEntries(string dir, string outPath)
{
    var events = ReadTsv(Path.Combine(dir, "map_events.tsv")).Where(e => e["kind"] != "dng_sign")
        .ToLookup(e => (Int(e["file"]), Int(e["proc"])));
    var rows = new List<string> { "file\tproc\tmap_events\treferrers" };
    foreach (var ((file, proc), refs) in EventEntries.FindReferrers(LoadScripts(dir)))
        rows.Add($"{file}\t{proc}\t{string.Join(',', events[(file, proc)].Select(e => $"{e["kind"]} {e["scene"]} {e["x"]} {e["y"]} {e["tile"]}"))}\t{string.Join(',', refs)}");
    File.WriteAllLines(outPath, rows);
    return 0;
}

static int WritePaths(string dir, string outPath)
{
    var rows = new List<string> { "id\tname\tfile\tstart_proc\tfound\tbits\tanswers\trolls\talign\tpartners\tfights\tother\tsteps\tpcs" };
    foreach (var (b, p) in BossPaths(dir))
        rows.Add($"{b.Id}\t{b.Name}\t{b.File}\t{b.Proc}\t{(p.Found ? 1 : 0)}\t{string.Join(',', p.Bits.Select(k => (k.Value ? "+" : "-") + k.Key))}\t" +
            $"{p.Answers}\t{p.Rolls}\t{p.Align:X}\t{p.Partners}\t{p.Fights}\t{string.Join(',', p.Other)}\t{p.Steps}\t{p.Trail}");
    File.WriteAllLines(outPath, rows);
    foreach (var r in rows) Console.WriteLine(r);
    return 0;
}

static int WriteCallers(string dir, string callersPath, string outPath)
{
    var scripts = LoadScripts(dir);
    var referrers = EventEntries.FindReferrers(scripts);
    var own = MapEventLocations(dir, PlaceMaps(ReadTsv(Path.Combine(dir, "maps.tsv"))));
    var ids = ReadCallerIds(callersPath);
    var rows = new List<string> { "id\tstart\tfound\tbattle\tbits\tanswers\trolls\talign\tpartners\tfights\treturns\tlevel\troom\tstock\titem\tother\tpcs" };
    foreach (var c in EventEntries.FindCallers(scripts, referrers, own, ids))
    {
        var p = c.Path;
        rows.Add($"{c.File}:{c.Proc}\t{c.StartFile}:{c.Start}\t{(p.Found ? 1 : 0)}\t{(c.Battle ? 1 : 0)}\t{string.Join(',', p.Bits.Select(k => (k.Value ? "+" : "-") + k.Key))}\t" +
            $"{p.Answers}\t{p.Rolls}\t{p.Align:X}\t{p.Partners}\t{p.Fights}\t{p.Returns}\t{p.Level}\t{(p.Room ? 1 : 0)}\t{string.Join(',', p.Stock)}\t{p.Item}\t{string.Join(',', p.Other)}\t{p.Trail}");
    }
    File.WriteAllLines(outPath, rows);
    return 0;
}

// event_callers.tsv: id FILE:PROC, reason, and an optional target pc (hex) in the procedure the path must reach.
static Dictionary<(int File, int Proc), int> ReadCallerIds(string path) =>
    ReadTsv(path).ToDictionary(r => { var f = r["id"].Split(':'); return (Int(f[0]), Int(f[1])); },
        r => r.TryGetValue("target", out var t) && t.Length > 0 ? Convert.ToInt32(t, 16) : -1);

static Dictionary<int, Script> LoadScripts(string dir)
{
    var files = new Dictionary<int, Script>();
    foreach (var r in ReadTsv(Path.Combine(dir, "event_disasm.tsv")))
    {
        int f = Int(r["file"]);
        if (!files.TryGetValue(f, out var s)) files[f] = s = new Script();
        int pc = Convert.ToInt32(r["pc"], 16);
        s.At[pc] = s.Code.Count;
        if (r["label"].Length > 0) s.Label[s.Code.Count] = Int(r["label"]);
        s.Code.Add((Int(r["proc"]), pc, Convert.ToInt32(r["op"], 16), r["args"].Length == 0 ? [] : r["args"].Split(',')));
    }
    foreach (var r in ReadTsv(Path.Combine(dir, "event_procs.tsv")))
        if (files.TryGetValue(Int(r["file"]), out var s)) s.ProcStart[Int(r["proc"])] = Convert.ToInt32(r["code_offset"], 16);
    return files;
}

static bool IsTalkFile(int file) => file >= TalkScripts.FirstFile && file <= TalkScripts.LastFile;

static (List<TalkScripts.Setup> Setups, SortedDictionary<(int File, int Proc), int> Talks) FindTalks(string dir, Dictionary<int, Script> scripts) =>
    TalkScripts.Find(scripts, new[] { "demons.tsv", "encounter_tables.tsv", "encounter_areas.tsv", "maps.tsv" }
        .Select(n => ReadTsv(Path.Combine(dir, n))).ToArray());

static int WriteTalks(string dir, string outPath)
{
    var scripts = LoadScripts(dir);
    var reaches = TalkScripts.FindReaches(scripts);
    var (setups, talks) = FindTalks(dir, scripts);
    var rows = new List<string> { "id	code	type	demon	hero_level	row	roll	map	x	y	dir	reached_by" };
    foreach (var (key, k) in talks)
    {
        var s = setups[k];
        rows.Add($"{key.File}:{key.Proc}	{s.Code:X2}	{s.Type}	{s.Demon}	{s.Level}	{s.Row}	{s.Roll}	{s.Map}	{s.X}	{s.Y}	{s.Dir}	" +
            string.Join(',', reaches[key].Select(r => $"{r.Code}/{r.Type}")));
    }
    File.WriteAllLines(outPath, rows);
    Console.WriteLine($"{talks.Count} talk procedures, {reaches.Count(r => r.Value.Count == 0)} reached by no talk, {setups.Count} setups");
    return 0;
}

// The driver's cmd rows: the hero's SWORD GUN COMP ITEM DEFEND, then the start menu's ESCAPE.
const int BattleCommandRows = 6;
const int FusionTopRows = 4; // the cathedral's top menu: two demons, three, leave, sword
const int ItemUseFirst = 176, ItemUseLast = 227; // Ointment to Indulgence
const int ItemFieldUse = 0x40, ItemBattleUse = 0x80; // item record byte 0

static int WriteIds(string kind, string dir)
{
    IEnumerable<string> ids = kind switch
    {
        "warp" => ReadTsv(Path.Combine(dir, "maps.tsv")).Select(r => r["id"]),
        "event" => ReadProcs(dir).Where(r => !IsTalkFile(Int(r["file"]))).Select(r => r["file"] + ":" + r["proc"]),
        "talk" => ReadProcs(dir).Where(r => IsTalkFile(Int(r["file"]))).Select(r => r["file"] + ":" + r["proc"]),
        "boss" => ReadTsv(Path.Combine(dir, "bosses.tsv")).Select(r => r["id"]),
        "map2d" => Place2D(ReadTsv(Path.Combine(dir, "maps.tsv"))).Keys.Order().Select(p => p.ToString()),
        "camp" => Enumerable.Range(0, Menus.CampTabs).SelectMany(t => Enumerable.Range(0, Menus.CampRows).Select(r => $"{t}:{r}")),
        "sysmenu" => Enumerable.Range(0, Menus.SysMenuRows).Select(r => r.ToString()),
        "battle" => Enumerable.Range(0, BattleCommandRows).Select(r => r.ToString()),
        "fusion" => Enumerable.Range(0, FusionTopRows).Select(r => r.ToString()),
        "saveload" => ["0"], // one run: the card states follow each other on the run's own card
        "savescreen" => ["0"], // one run, as saveload
        "menu" => MenuProcs(dir),
        "shop" => ShopIds(dir),
        "rag" => ["0"], // one run: the trades follow each other in one visit
        "campitem" => UseItems(dir, ItemFieldUse),
        "battleitem" => UseItems(dir, ItemBattleUse),
        "branch" => Branches.GetIds(LoadScripts(dir)),
        "rooms" => PlaceMaps(ReadTsv(Path.Combine(dir, "maps.tsv"))).Values
            .Concat(ReadTsv(Path.Combine(dir, "maps.tsv")).Where(r => r["scene"] == "1").Select(r => Int(r["map"])))
            .Distinct().Order().Select(m => m.ToString()),
        _ => throw new ArgumentException($"{nameof(WriteIds)}: unknown kind {kind}"),
    };
    foreach (var id in ids) Console.WriteLine(id);
    return 0;
}

// The use items whose record's first byte has FLAG: the camp's ITEM list (Camp_Item_ListByKind) or the battle's.
static IEnumerable<string> UseItems(string dir, int flag) =>
    ReadTsv(Path.Combine(dir, "items.tsv"))
        .Where(r => Int(r["id"]) is >= ItemUseFirst and <= ItemUseLast && (Convert.FromHexString(r["record"])[0] & flag) != 0)
        .Select(r => r["id"]);

// Event procedures that open an overlay menu: op 59 shop, 6C healer, 6E terminal, 5E code_t 30 fusion and 75 party pick.
static IEnumerable<string> MenuProcs(string dir) =>
    ReadTsv(Path.Combine(dir, "event_disasm.tsv"))
        .Where(r => !IsTalkFile(Int(r["file"])) && (r["op"] is "59" or "6C" or "6E" ||
            (r["op"] == "5E" && r["args"].Split(',')[0] is "30" or "75")))
        .Select(r => (File: Int(r["file"]), Proc: Int(r["proc"]))).Distinct().Order().Select(k => $"{k.File}:{k.Proc}");

// Shop ids FILE:PROC:MACCA:ITEM per shop procedure (op 59): a poor wallet that buys every row but the first (its
// ITEM is carried 99 times) and the last (one macca short), and a rich one near the money cap (alone when the poor
// wallet would reach the cap).
const int ShopRichMacca = 999990;
const int ShopSpareItem = 176; // Ointment: the 99 count of a shop with no stock (the antique dealer's message)

static IEnumerable<string> ShopIds(string dir)
{
    var seen = new HashSet<string>();
    foreach (var r in ReadTsv(Path.Combine(dir, "shops.tsv")))
    {
        string proc = r["opened_by(file.proc <- trigger file.entry: kind scene x y place)"].Split(' ')[0];
        if (proc.StartsWith("17.") || !proc.Contains('.') || !seen.Add(proc)) continue;
        string key = proc.Replace('.', ':');
        var prices = r["buy_prices"].Split(',', StringSplitOptions.RemoveEmptyEntries).Select(Int).ToList();
        var stock = r["stock_ids"].Split(',', StringSplitOptions.RemoveEmptyEntries).Select(Int).ToList();
        int first = stock.Count > 0 ? stock[0] : ShopSpareItem;
        if (prices.Count > 0 && prices.Sum() - prices[0] - 1 < ShopRichMacca)
            yield return $"{key}:{prices.Sum() - prices[0] - 1}:{first}";
        yield return $"{key}:{ShopRichMacca}:{first}";
    }
}

// Procedure table rows with code; offset FFFF is an empty table entry (1:28).
static IEnumerable<Dictionary<string, string>> ReadProcs(string dir) =>
    ReadTsv(Path.Combine(dir, "event_procs.tsv")).Where(r => r["code_offset"] != "FFFF");

static string IdKey(string path)
{
    var parts = Path.GetFileName(path).Split(':');
    return string.Concat(parts.Select(p => int.TryParse(p, out int v) ? v.ToString("D6") : p));
}

// IDB function per (TEXT or overlay) address from smt1_names.tsv: kind, addr, canonical, segment, name.
static Dictionary<uint, (string seg, string name)> ReadFuncs(string namesPath)
{
    var funcs = new Dictionary<uint, (string, string)>();
    foreach (var r in ReadTsv(namesPath))
    {
        if (r["kind"] != "func") continue;
        string seg = r["segment"];
        if (seg != "TEXT" && !seg.StartsWith("data000")) continue;
        funcs[Convert.ToUInt32(r["addr"], 16)] = (seg, r["name"]);
    }
    return funcs;
}

static bool IsDefaultName(string name) => name.StartsWith("sub_") || name.StartsWith("func_") || name.StartsWith("nullsub_");

static int WriteCoverage(string namesPath, string prefix, string[] sweeps)
{
    var funcs = ReadFuncs(namesPath);
    var hitBy = new Dictionary<uint, SortedDictionary<string, List<string>>>();
    var summary = new List<string> { "sweep\truns\tfunctions\tnew\tnew_default_name\ttotal_after" };
    var seen = new HashSet<uint>();
    foreach (var spec in sweeps)
    {
        var (sweep, dir) = (spec.Split('=')[0], spec.Split('=', 2)[1]);
        var sweepHits = new HashSet<uint>();
        int runs = 0;
        foreach (var run in Directory.GetDirectories(dir).OrderBy(IdKey))
        {
            var named = Path.Combine(run, "named.tsv");
            if (!File.Exists(named)) continue;
            runs++;
            string id = Path.GetFileName(run);
            foreach (var line in File.ReadLines(named).Skip(1))
            {
                var f = line.Split('\t');
                if (f.Length < 9 || f[7] == "") continue;
                uint a = Convert.ToUInt32(f[7], 16);
                if (!funcs.ContainsKey(a)) continue;
                sweepHits.Add(a);
                if (!hitBy.TryGetValue(a, out var by)) hitBy[a] = by = new();
                if (!by.TryGetValue(sweep, out var ids)) by[sweep] = ids = new();
                if (ids.Count == 0 || ids[^1] != id) ids.Add(id);
            }
        }
        var fresh = sweepHits.Where(a => !seen.Contains(a)).ToList();
        seen.UnionWith(sweepHits);
        summary.Add($"{sweep}\t{runs}\t{sweepHits.Count}\t{fresh.Count}\t{fresh.Count(a => IsDefaultName(funcs[a].name))}\t{seen.Count}");
    }
    summary.Add($"all\t\t{seen.Count}\t\t\t{seen.Count} of {funcs.Count} TEXT and overlay functions");
    File.WriteAllLines(prefix + "_summary.tsv", summary);
    var rows = new List<string> { "addr\tsegment\tname\tsweeps\tids" };
    foreach (var (a, by) in hitBy.OrderBy(h => h.Key))
        rows.Add($"{a:x8}\t{funcs[a].seg}\t{funcs[a].name}\t{string.Join(',', by.Keys)}\t" +
            string.Join(' ', by.Select(b => $"{b.Key}:{(b.Value.Count > 8 ? b.Value.Count + "ids" : string.Join(',', b.Value))}")));
    File.WriteAllLines(prefix + "_funcs.tsv", rows);
    var never = new List<string> { "addr\tsegment\tname\tdefault_name" };
    foreach (var (a, f) in funcs.OrderBy(f => f.Key))
        if (!seen.Contains(a))
            never.Add($"{a:x8}\t{f.seg}\t{f.name}\t{(IsDefaultName(f.name) ? 1 : 0)}");
    File.WriteAllLines(prefix + "_never.tsv", never);
    foreach (var s in summary) Console.WriteLine(s);
    Console.WriteLine($"never hit {never.Count - 1} ({never.Count(l => l.EndsWith("\t1"))} default names)");
    return 0;
}

// Event script instructions of one file (event_disasm.tsv), in pc order, and its procedure start pcs.
class Script
{
    public List<(int Proc, int Pc, int Op, string[] Args)> Code = new();
    public Dictionary<int, int> At = new();       // pc -> index
    public Dictionary<int, int> ProcStart = new(); // proc -> pc
    public Dictionary<int, int> Label = new();     // index -> label operand (op 2F: the proc it calls)
    public int CallIndex(int i) => Label.TryGetValue(i, out int proc) ? ProcIndex(proc) : -1;
    public int Arg(int i, int k) => k < Code[i].Args.Length && int.TryParse(Code[i].Args[k], out int v) ? v : int.MinValue;
    public int ProcIndex(int proc) => ProcStart.TryGetValue(proc, out int pc) && At.TryGetValue(pc, out int i) ? i : -1;
}

// What a boss path needs from a new game: event bits before the start, window answers in order (yes/no 'y'/'n',
// choice digit), random rolls in order ('j' jump, 'f' fall through), hero alignment (0 keep, else the u16 value),
// partners to join (bit per character 1-3), the fights won before it, the battle returns it falls through (a 55 whose
// battle hands back a round end), the hero level it needs (0 keep), a demon to have in the COMP stock and an item to
// carry (-1 none), whether it needs a free COMP stock record (Room) and the conditions the driver does not set.
record BossPath(bool Found, SortedDictionary<int, bool> Bits, string Answers, string Rolls, int Align, int Partners,
    int Fights, List<string> Other, int Steps, string Trail = "", int Returns = 0, int Level = 0, IReadOnlyList<int>? Stock = null, int Item = -1,
    bool Room = false)
{
    public IReadOnlyList<int> Stock { get; init; } = Stock ?? [];
}

static class PathSolver
{
    // New game: hero alignment byte 0x80 (neutral), no gold, magnetite, items or partners.
    const int AlignStart = 0x80;

    public static readonly BossPath None = new(false, new(), "", "", 0, 0, 0, new(), 0);

    // Demons a path can need in the COMP stock (the three Seraphim of 13:45).
    public const int StockMax = 3;

    // Any demon in the COMP stock for code_t_6bgaai, which only checks that one lives (Gabriel).
    const int AnyStockDemon = 32;

    record State(int Index, bool Set, SortedDictionary<int, bool> Known, SortedDictionary<int, bool> Bits, string Answers,
        string Rolls, int Lo, int Hi, int Partners, int Fights, List<string> Other, int Steps, PcList? Trail = null,
        int Joined = 0, int Left = 0, int Returns = 0, int LevelLo = 1, int LevelHi = 99, int Enemy = -1, IReadOnlyList<int>? Stock = null, int Item = -1, bool Room = false)
    {
        public string Key => $"{Index}|{Set}|{string.Join(",", Known.Select(k => (k.Value ? "+" : "-") + k.Key))}|{Lo}-{Hi}|{Partners}|{Joined}|{Left}" +
            $"|{LevelLo}-{LevelHi}|{Enemy}|{string.Join(",", Stock ?? [])}|{Item}|{Room}";
    }

    // Cheapest path from the start procedure through the enemy set pc to the fight pc. Free edges: fall-through, 2F
    // call proc (into it or past it), 43 goto proc, 42 bit check, 5C yes/no, 49 choice and the outcomes a new game
    // gives; forced rolls, alignment, partners and earlier fights cost more; conditions the driver cannot set cost most.
    public static BossPath Solve(Script s, int startProc, int setPc, int fightPc)
    {
        int start = s.ProcIndex(startProc);
        if (start < 0 || !s.At.ContainsKey(setPc) || !s.At.ContainsKey(fightPc)) return None;
        var queue = new PriorityQueue<State, int>();
        var seen = new HashSet<string>();
        queue.Enqueue(new State(start, false, new(), new(), "", "", 0, 255, 0, 0, new(), 0), 0);
        int expanded = 0;
        while (queue.TryDequeue(out var st, out int cost) && expanded++ < 300000)
        {
            int i = st.Index;
            bool set = st.Set || s.Code[i].Pc == setPc;
            if (set && s.Code[i].Pc == fightPc)
            {
                int align = st.Lo <= AlignStart && AlignStart <= st.Hi ? 0 : ((st.Lo + st.Hi) / 2) << 8;
                return new(true, st.Bits, st.Answers, st.Rolls, align, st.Partners, st.Fights, st.Other, st.Steps, PcList.Format(st.Trail),
                    st.Returns, st.LevelLo > 1 ? st.LevelLo : 0, st.Stock, st.Item, st.Room);
            }
            if (!seen.Add(st.Key)) continue;
            int op = s.Code[i].Op;
            string a0 = s.Code[i].Args.FirstOrDefault() ?? "";
            void Go(State to, int c)
            {
                if (to.Index < 0 || to.Index >= s.Code.Count || to.Lo > to.Hi || to.LevelLo > to.LevelHi) return;
                queue.Enqueue(to with { Set = set, Steps = st.Steps + 1, Trail = new PcList(s.Code[i].Pc, st.Trail) }, cost + c);
            }
            var Next = st with { Index = i + 1 };
            State ToProc(int arg) { int p = s.Arg(i, arg); return st with { Index = p == int.MinValue ? -1 : s.ProcIndex(p) }; }
            State Note(State x, string what) => x with { Other = new List<string>(x.Other) { what } };
            // X with the event bits set as WANT says, or null when the path already knows one the other way.
            State? SetBits(State x, params (int Bit, bool On)[] want)
            {
                var known = new SortedDictionary<int, bool>(st.Known);
                var bits = new SortedDictionary<int, bool>(st.Bits);
                foreach (var (bit, on) in want)
                {
                    if (known.TryGetValue(bit, out bool v)) { if (v != on) return null; continue; }
                    known[bit] = on;
                    bits[bit] = on;
                }
                return x with { Known = known, Bits = bits };
            }
            switch (op)
            {
            case 0x3E: case 0x30: case 0x2E: case >= 0x16 and <= 0x1F: break;
            case 0x43: Go(ToProc(0), 0); break;
            case 0x2F: Go(st with { Index = s.CallIndex(i) }, 0); Go(Next, 0); break; // call proc, then the next command
            case 0x40: case 0x41:
            {
                int bit = s.Arg(i, 0);
                var kn = new SortedDictionary<int, bool>(st.Known);
                if (bit != int.MinValue) kn[bit] = op == 0x40;
                Go(Next with { Known = kn }, 0);
                break;
            }
            case 0x42:
            {
                int bit = s.Arg(i, 0);
                if (bit == int.MinValue) { Go(Note(Next, "flag?"), 1); Go(Note(ToProc(1), "flag?"), 1); break; }
                foreach (bool on in new[] { true, false })
                {
                    if (st.Known.TryGetValue(bit, out bool v) && v != on) continue;
                    var kn = new SortedDictionary<int, bool>(st.Known) { [bit] = on };
                    var bits = st.Bits;
                    if (!st.Known.ContainsKey(bit)) bits = new SortedDictionary<int, bool>(st.Bits) { [bit] = on };
                    Go((on ? ToProc(1) : Next) with { Known = kn, Bits = bits }, 0);
                }
                break;
            }
            case 0x5C: Go(ToProc(0) with { Answers = st.Answers + "y" }, 0); Go(Next with { Answers = st.Answers + "n" }, 0); break;
            case 0x49:
                for (int k = 0; k <= s.Arg(i, 0) && k < 7; k++) Go(ToProc(2 + 2 * k) with { Answers = st.Answers + k }, 0);
                break;
            case 0x67: // DAChrAlignTypeGet(0): 0 below 0x70 -> a0, 2 from 0x90 -> a1, else fall through
                Go(ToProc(0) with { Hi = Math.Min(st.Hi, 0x6F) }, 1);
                Go(ToProc(1) with { Lo = Math.Max(st.Lo, 0x90) }, 1);
                Go(Next with { Lo = Math.Max(st.Lo, 0x70), Hi = Math.Min(st.Hi, 0x8F) }, 0);
                break;
            case 0x4E: // evtCmdIfNoItem: item a0 missing -> a1
            {
                int item = s.Arg(i, 0);
                if (st.Item != item) Go(ToProc(1), 0);
                if (item >= 0 && (st.Item < 0 || st.Item == item)) Go(Next with { Item = item }, st.Item == item ? 0 : 2);
                else Go(Note(Next, $"item{a0}"), 8);
                break;
            }
            case 0x4A: case 0x4C: // gold, magnetite below a0 -> a1
            {
                string what = op == 0x4A ? "gold" : "mag";
                Go(ToProc(1), 0);
                Go(Note(Next, $"{what}{a0}"), 8);
                break;
            }
            case 0x5B: // D1RandGet() <= a0 -> a1 (the driver forces the roll)
                Go(ToProc(1) with { Rolls = st.Rolls + "j" }, 1);
                Go(Next with { Rolls = st.Rolls + "f" }, 1);
                break;
            case 0x58: // code_m_talk: a character of mestalktbl[a0] (bit per character 0-3) missing -> a1
            {
                // Partners in the party now: joined at the start or by the path, less those the path removed. One
                // the path removed cannot be joined at the start instead.
                int mask = TalkMasks[Math.Clamp(s.Arg(i, 0), 0, TalkMasks.Length - 1)] >> 1;
                int missing = mask & ~((st.Partners | st.Joined) & ~st.Left);
                if (missing != 0) Go(ToProc(1), 0);
                if ((missing & st.Left) == 0) Go(Next with { Partners = st.Partners | missing }, missing != 0 ? 2 : 0);
                break;
            }
            case 0x71: Go(Note(Next, "dir"), 8); for (int k = 0; k < s.Arg(i, 0) && k < 7; k++) Go(Note(ToProc(2 + 2 * k), "dir"), 8); break;
            case 0x5E:
            {
                int t = s.Arg(i, 0);
                var stock = st.Stock ?? [];
                State AddStock(int demon) => Next with { Stock = [.. stock.Append(demon).Order()] };
                if (t == 8) // code_t_08nakc: a1 >= 4 and enemy group a1 & 1's demon not in the COMP stock -> a2
                {
                    int group = s.Arg(i, 1);
                    if (group < 4) { Go(Next, 0); break; }
                    if ((group & 1) != 0 || st.Enemy < 0 || (!stock.Contains(st.Enemy) && stock.Count >= StockMax))
                    {
                        Go(ToProc(2), 0);
                        Go(Note(Next, "t8 stock"), 8);
                        break;
                    }
                    if (stock.Contains(st.Enemy)) { Go(Next, 0); break; }
                    Go(ToProc(2), 0);
                    Go(AddStock(st.Enemy), 2);
                    break;
                }
                if (t == 107) // code_t_6bgaai: no living demon in chr 4-15 -> a1
                {
                    Go(ToProc(1), 0);
                    Go(stock.Count > 0 ? Next : AddStock(AnyStockDemon), stock.Count > 0 ? 0 : 2);
                    break;
                }
                if (t == 9) // code_t_09nmax: COMP stock full -> a1
                {
                    Go(Next with { Room = true }, 0);
                    Go(Note(ToProc(1), "t9"), 8);
                    break;
                }
                if (t == 6) // code_t_06lvhk: hero level below a1 -> a2
                {
                    int level = s.Arg(i, 1);
                    Go(Next with { LevelLo = Math.Max(st.LevelLo, level) }, st.LevelLo >= level ? 0 : 2);
                    Go(ToProc(2) with { LevelHi = Math.Min(st.LevelHi, level - 1) }, 0);
                    break;
                }
                int who = s.Arg(i, 1), whoBit = who >= 1 && who <= 3 ? 1 << (who - 1) : 0;
                if (t == 38 && whoBit != 0) { Go(Next with { Joined = st.Joined | whoBit, Left = st.Left & ~whoBit }, 0); break; } // code_t_26join
                if (t == 39 && whoBit != 0) { Go(Next with { Left = st.Left | whoBit, Joined = st.Joined & ~whoBit }, 0); break; } // code_t_27nout
                if (t == 108) // code_t_6cendi: event bits B6 and C7 -> a1, C7 only -> a2, B6 only -> a3, neither falls through
                {
                    foreach (var (b6, c7, slot) in new[] { (true, true, 1), (false, true, 2), (true, false, 3), (false, false, -1) })
                        if (SetBits(slot < 0 ? Next : ToProc(slot), (0xB6, b6), (0xC7, c7)) is { } ending) Go(ending, 0);
                    break;
                }
                if (t == 5) // hero alignment byte outside [a1, a2] -> a3
                {
                    int lo = s.Arg(i, 1), hi = s.Arg(i, 2);
                    Go(Next with { Lo = Math.Max(st.Lo, lo), Hi = Math.Min(st.Hi, hi) }, 1);
                    if (st.Lo < lo) Go(ToProc(3) with { Hi = Math.Min(st.Hi, lo - 1) }, 1);
                    if (st.Hi > hi) Go(ToProc(3) with { Lo = Math.Max(st.Lo, hi + 1) }, 1);
                    break;
                }
                Go(Next, 0);
                if (CodeTJumps.TryGetValue(t, out var slots))
                    foreach (int k in slots) Go(Note(ToProc(k), $"t{t}"), 8);
                break;
            }
            case >= 0x20 and <= 0x25: Go(Note(Next, "cmp"), 1); break;
            case 0x4F: Go(Next with { Enemy = Math.Max(-1, s.Arg(i, 0)) }, 0); break; // evtCmdSetEnemy: enemy group 0 demon a0
            case 0x55: // fight starts (kind 1-3), kind 0 resumes; a round end falls through, a1 runs after a won fight
                Go(Next with { Returns = st.Returns + 1 }, 1);
                Go(ToProc(1) with { Fights = st.Fights + 1 }, 4);
                break;
            default: Go(Next, 0); break;
            }
        }
        return None;
    }

    // mestalktbl (800AD034): characters code_m_talk needs, bit per character 0-3.
    static readonly int[] TalkMasks = [1, 2, 4, 8, 3, 5, 9, 6, 10, 12, 7, 11, 13, 14, 15];

    // Op 5E code_t handlers that jump to procTable[a<slot>] (smt1catalog CodeTJumps).
    public static readonly Dictionary<int, int[]> CodeTJumps = new()
    {
        [0] = [2], [5] = [3], [6] = [1, 2], [8] = [2], [9] = [1], [19] = [1], [21] = [2], [22] = [1], [33] = [1], [34] = [1],
        [43] = [2], [45] = [3], [46] = [3], [60] = [1], [64] = [1], [65] = [2], [68] = [1], [72] = [1], [73] = [1], [75] = [1],
        [77] = [1, 2, 3], [86] = [1], [88] = [2], [95] = [1], [103] = [1], [107] = [1], [108] = [1, 2, 3], [112] = [1],
    };
}

// Pcs a boss path ran through, newest first (shared tails keep the search cheap).
record PcList(int Pc, PcList? Prev)
{
    public static string Format(PcList? l)
    {
        var pcs = new List<string>();
        for (; l != null; l = l.Prev) pcs.Add(l.Pc.ToString("X4"));
        pcs.Reverse();
        return string.Join(' ', pcs);
    }
}

record Boss(int Id, int File, int Proc, int Scene, int Map, int X, int Y, int Dir, string Name, int SetPc, int FightPc, int Demon);

// The party a player brings to a boss the new game's level 1 hero loses (a fight on the way is lost): the hero at the
// highest enemy level of the fights (the path's on its trail and the boss's), the three strongest ally demons of at most
// that level, the next ones in the COMP stock, and per equipment slot the shop item with the highest power the hero may equip. Level 0: the driver's
// default boss party.
record BossParty(int Level, int[] Demons, int[] Stock, int[] Equip);

static class BossParties
{
    // Bosses whose fights the default party loses.
    public static readonly HashSet<int> Ids = [13, 23, 57, 58, 77, 78];
    // Equipment slots in DAChrEquipSet order (D1ChrEquipInitTable rows: sword, gun, four armor pieces, bullets).
    public static readonly string[] SlotKinds = ["sword", "gun", "helmet", "armor", "gloves", "boots", "bullet"];
    // Item record byte 0: who may equip it, 0x80 the hero, 0x40 the heroine, bit (DAChrAlignTypeGet) per alignment.
    public const int HeroBit = 0x80;
    public const int DemonCount = 3;
    // BtCondChek: a member with these status bits does not act; DEAD and DYING of them.
    public const int DisabledStatus = 0xF078;
    public const int DeadStatus = 0xC000;
    // Cure items bought per status (LoadCures).
    public const int CureCount = 3;
    // skills.tsv type of the recovery and support skills (Dia, Patra, Paraladi, ...).
    public const string RecoverySkillType = "15";
    // The COMP stock after the party: the next allies down the same order, up to the 12 demon records (chr 4-15)
    // less the party's; the driver adds them while the stock has room.
    public const int StockCount = 9;
    public static readonly BossParty None = new(0, new int[DemonCount], [.. Enumerable.Repeat(-1, StockCount)],
        [.. SlotKinds.Select(_ => -1)]);
}

// The overlay an event procedure needs in the window: the first command on any path from its start that calls into an
// overlay (evtCmdTable entries and the code_t handlers that call ovlX stubs), unless a load overlay command (74) comes
// first. Only procedures that need another overlay than the battle overlay (0, which the driver loads by default).
static class EventOverlays
{
    const int Battle = 0;

    static int GetOverlay(Script s, int i)
    {
        int op = s.Code[i].Op;
        return op switch
        {
            >= 0x7C and <= 0x8B => 7,                     // picture and typed text commands: overlay 7 entries
            0x59 or 0x6C => 4,                            // shop, heal
            0x6D => 5,                                    // rag
            0x6E => 3,                                    // terminal
            0x55 or 0x56 or 0x73 => Battle,
            0x5E => s.Arg(i, 0) switch
            {
                30 or 95 or 99 or 100 => 2,               // code_t_1egats, 5fn1ue, 63chga, 64waga: unite
                44 => 6,                                  // code_t_2cname: name entry
                118 => Battle,                            // code_t_76allk: battle talk
                _ => -1,
            },
            _ => -1,
        };
    }

    public static IEnumerable<int> GetNext(Script s, int i)
    {
        int ToProc(int k) { int p = s.Arg(i, k); return p == int.MinValue ? -1 : s.ProcIndex(p); }
        int op = s.Code[i].Op;
        switch (op)
        {
        case 0x3E: case 0x30: case 0x2E: case >= 0x16 and <= 0x1F: yield break;
        case 0x43: yield return ToProc(0); yield break;
        case 0x2F: yield return s.CallIndex(i); break;
        case 0x42: case 0x4A: case 0x4C: case 0x4E: case 0x5B: case 0x58: case 0x55: yield return ToProc(1); break;
        case 0x5C: yield return ToProc(0); break;
        case 0x67: yield return ToProc(0); yield return ToProc(1); break;
        case 0x49: for (int k = 0; k <= s.Arg(i, 0) && k < 7; k++) yield return ToProc(2 + 2 * k); yield break;
        case 0x71: for (int k = 0; k < s.Arg(i, 0) && k < 7; k++) yield return ToProc(2 + 2 * k); break;
        case 0x5E:
            if (s.Arg(i, 0) == 5) yield return ToProc(3);
            else if (PathSolver.CodeTJumps.TryGetValue(s.Arg(i, 0), out var slots)) foreach (int k in slots) yield return ToProc(k);
            break;
        }
        yield return i + 1;
    }

    public static SortedDictionary<(int File, int Proc), int> Find(Dictionary<int, Script> files)
    {
        var result = new SortedDictionary<(int, int), int>();
        foreach (var (file, s) in files)
            foreach (int proc in s.ProcStart.Keys)
            {
                int start = s.ProcIndex(proc);
                if (start < 0) continue;
                var seen = new HashSet<int> { start };
                var queue = new Queue<int>([start]);
                int overlay = -1;
                while (overlay < 0 && queue.TryDequeue(out int i))
                {
                    if (s.Code[i].Op == 0x74) continue;
                    overlay = GetOverlay(s, i);
                    foreach (int n in GetNext(s, i))
                        if (n >= 0 && n < s.Code.Count && seen.Add(n)) queue.Enqueue(n);
                }
                if (overlay > Battle) result[(file, proc)] = overlay;
            }
        return result;
    }
}

// Procedures of the same file whose commands lead into a procedure's start: a jump, branch or call (2F) to it, or
// running past their last command into it.
static class EventEntries
{
    public static SortedDictionary<(int File, int Proc), SortedSet<int>> FindReferrers(Dictionary<int, Script> files)
    {
        var result = new SortedDictionary<(int, int), SortedSet<int>>();
        foreach (var (file, s) in files)
        {
            var procAt = new Dictionary<int, List<int>>();
            foreach (var (proc, _) in s.ProcStart)
            {
                int start = s.ProcIndex(proc);
                if (start < 0) continue;
                if (!procAt.TryGetValue(start, out var list)) procAt[start] = list = new();
                list.Add(proc);
                result[(file, proc)] = new SortedSet<int>();
            }
            for (int i = 0; i < s.Code.Count; i++)
                foreach (int n in EventOverlays.GetNext(s, i))
                {
                    if (!procAt.TryGetValue(n, out var procs)) continue;
                    foreach (int p in procs)
                        if (p != s.Code[i].Proc) result[(file, p)].Add(s.Code[i].Proc);
                }
        }
        return result;
    }

    // Battle: the procedure starts or resumes a battle itself (55).
    public record struct Caller(int File, int Proc, int StartFile, int Start, int PcStart, int PcEnd, int PcTarget, BossPath Path, bool Battle);

    // The procedure each listed one is started from: the nearest procedure the field starts (map event) from which a
    // path reaches it, as play starts it; the path gives the bits, answers and alignment it needs. Without one, its
    // referrer chain up to the first procedure not listed: a referrer not listed wins, then one the field starts, then
    // one that sets up a battle (55 start), an enemy (4F) or a picture. A procedure the field starts with no such
    // ancestor is its own caller (a step event). One with no referrer in its file is started from the first procedure
    // that calls it (62 FILE PROC).
    public static List<Caller> FindCallers(Dictionary<int, Script> files, SortedDictionary<(int File, int Proc), SortedSet<int>> referrers,
        Dictionary<(int, int), Location> own, Dictionary<(int File, int Proc), int> listed)
    {
        var result = new List<Caller>();
        foreach (var (file, proc) in listed.Keys.Order())
        {
            var s = files[file];
            int pcStart = s.ProcStart[proc];
            int target = listed[(file, proc)] >= 0 ? listed[(file, proc)] : pcStart;
            int pcEnd = s.ProcStart.Values.Where(pc => pc > pcStart).DefaultIfEmpty(0xFFFF).Min();
            bool battle = s.Code.Any(c => c.Proc == proc && c.Op == 0x55);
            var started = GetAncestors(referrers, file, proc).Where(a => own.ContainsKey((file, a)))
                .Select(a => (a, path: PathSolver.Solve(s, a, pcStart, target))).Where(x => x.path.Found).ToList();
            if (started.Count > 0)
            {
                var (a, path) = started.FirstOrDefault(x => x.path.Other.Count == 0, started[0]);
                result.Add(new(file, proc, file, a, pcStart, pcEnd, target, path, battle));
                continue;
            }
            if (own.ContainsKey((file, proc)))
            {
                result.Add(new(file, proc, file, proc, pcStart, pcEnd, target, PathSolver.Solve(s, proc, pcStart, target), battle));
                continue;
            }
            int start = proc;
            var seen = new HashSet<int> { proc };
            while (listed.ContainsKey((file, start)) && referrers.TryGetValue((file, start), out var refs) && refs.Count > 0)
            {
                int next = refs.OrderByDescending(r => (listed.ContainsKey((file, r)) ? 0 : 4) + (own.ContainsKey((file, r)) ? 2 : 0) +
                    (HasSetupOp(s, r) ? 1 : 0)).ThenBy(r => r).First();
                if (!seen.Add(next)) break;
                start = next;
            }
            int startFile = file;
            if (start == proc)
            {
                var calls = files.SelectMany(f => f.Value.Code.Where(c => c.Op == 0x62 && c.Args.Length >= 2 && c.Args[0] == $"{file}" &&
                    c.Args[1] == $"{proc}").Select(c => (f.Key, c.Proc))).Order().ToList();
                if (calls.Count == 0) continue;
                (startFile, start) = calls[0];
            }
            var chain = startFile == file ? PathSolver.Solve(s, start, pcStart, target) : PathSolver.None;
            result.Add(new(file, proc, startFile, start, pcStart, pcEnd, target, chain, battle));
        }
        return result;
    }

    // Procedures that lead into FILE PROC, nearest first.
    static List<int> GetAncestors(SortedDictionary<(int File, int Proc), SortedSet<int>> referrers, int file, int proc)
    {
        var order = new List<int>();
        var seen = new HashSet<int> { proc };
        var queue = new Queue<int>([proc]);
        while (queue.TryDequeue(out int p))
            foreach (int r in referrers[(file, p)])
                if (seen.Add(r)) { order.Add(r); queue.Enqueue(r); }
        return order;
    }

    static bool HasSetupOp(Script s, int proc) =>
        s.Code.Any(c => c.Proc == proc && (c.Op is 0x4F or 0x45 or 0x46 or 0x47 || (c.Op == 0x55 && c.Args.Length > 0 && c.Args[0] != "0")));

    /// Background: the 2D map background (Get2dBgNo) whose area entries hold the location; bg1-3 entries get bg1.
    public record struct Location(int Scene, int Map, int X, int Y, int Dir, int Background);

    // The procedure's own location (the field starts it there), else the nearest referrer's, breadth first.
    public static SortedDictionary<(int File, int Proc), Location> FindLocations(Dictionary<(int, int), Location> own,
        SortedDictionary<(int File, int Proc), SortedSet<int>> referrers)
    {
        var result = new SortedDictionary<(int, int), Location>();
        foreach (var (key, _) in referrers)
        {
            var seen = new HashSet<int> { key.Proc };
            var queue = new Queue<int>([key.Proc]);
            while (queue.TryDequeue(out int p))
            {
                if (own.TryGetValue((key.File, p), out var l)) { result[key] = l; break; }
                foreach (int r in referrers[(key.File, p)])
                    if (seen.Add(r)) queue.Enqueue(r);
            }
        }
        return result;
    }
}

// Battle talk scripts (event files 32-40, mode 999, evtTalkCmdTable): BtTalkRun starts 40:0 for the enemy the TALK
// command targets. 40:0 checks the demon (code_b_zoku: race below 11 jumps away; a hero below its level or of another
// alignment adds 0x50 to its talk code, from the demon table's ext byte), then the player's choice (select) gives the
// talk type, and code_b_saki (op 43) calls the entry of the code's high nibble and that type. The talk item starts a
// procedure in place of 40:0 with the code and type of a talk that reaches it, against a demon with that code.
static class TalkScripts
{
    public const int FirstFile = 32, LastFile = 40, StartFile = 40;

    // code_b_saki_tbl1 and tbl2 (800AD30C, 800AD340): the entry per talk code high nibble for talk type 0 and 1.
    static readonly (int File, int Proc)[][] Entries =
    [
        [(34, 0), (38, 0), (36, 0), (33, 27), (33, 0), (32, 82), (32, 82), (32, 20), (32, 0), (32, 0), (40, 62), (40, 71), (40, 75)],
        [(35, 0), (39, 0), (37, 0), (33, 36), (33, 11), (32, 113), (32, 113), (32, 48), (32, 7), (32, 7), (40, 64), (40, 71), (40, 77)],
    ];
    public const int CodeCount = 13;
    const int RaceTalkMin = 11;   // code_b_zoku: a race below it does not talk
    const int CodeShift = 0x50;   // code_b_zoku adds it below code 0x50

    public record struct Setup(int Code, int Type, int Demon, int Level, int Row, int Roll, int Map, int X, int Y, int Dir);

    // Instructions after instruction I of FILE in mode 999 with talk code nibble H and type T (-1 before code_b_saki).
    static IEnumerable<(int File, int Index, int Type)> GetNext(Dictionary<int, Script> files, int file, int i, int h, int t)
    {
        var s = files[file];
        var (_, _, op, _) = s.Code[i];
        int ToProc(int k) { int p = s.Arg(i, k); return p == int.MinValue ? -1 : s.ProcIndex(p); }
        var jumps = new List<int>();
        bool fall = true;
        switch (op)
        {
        case 0x40: case 0x42: case 0x49: case 0x5B: case 0x63: jumps.Add(ToProc(0)); break;
        case 0x41: jumps.Add(ToProc(0)); jumps.Add(ToProc(1)); break;
        case 0x44: case 0x45: case 0x46: case 0x47: case 0x48: case 0x4A: case 0x4B: case 0x4C: case 0x5F: case 0x62:
            jumps.Add(ToProc(1)); break;
        case 0x57: for (int k = 0; k < 4; k++) jumps.Add(ToProc(k)); fall = false; break;
        case 0x59: jumps.Add(ToProc(0)); fall = false; break;
        case 0x5C: for (int k = 0; k <= s.Arg(i, 0) && k < 8; k++) jumps.Add(ToProc(2 + 2 * k)); fall = false; break;
        case 0x64: fall = false; break;
        case 0x43:
        {
            int type = s.Arg(i, 0);
            if (type is 0 or 1 && h < Entries[type].Length)
            {
                var (ef, ep) = Entries[type][h];
                int n = files.TryGetValue(ef, out var es) ? es.ProcIndex(ep) : -1;
                if (n >= 0) yield return (ef, n, type);
            }
            yield break;
        }
        case 0x5E:
        {
            int cf = s.Arg(i, 0) + 32;
            int n = files.TryGetValue(cf, out var cs) ? cs.ProcIndex(s.Arg(i, 1)) : -1;
            if (n >= 0) yield return (cf, n, t);
            yield break;
        }
        }
        foreach (int j in jumps)
            if (j >= 0) yield return (file, j, t);
        if (fall && i + 1 < s.Code.Count) yield return (file, i + 1, t);
    }

    // Per talk procedure the (code nibble, type) pairs of the talks from 40:0 whose script reaches its start.
    public static SortedDictionary<(int File, int Proc), SortedSet<(int Code, int Type)>> FindReaches(Dictionary<int, Script> files)
    {
        var reached = new Dictionary<(int File, int Index), SortedSet<(int, int)>>();
        int start = files[StartFile].ProcIndex(0);
        for (int h = 0; h < CodeCount; h++)
        {
            var seen = new HashSet<(int, int, int)> { (StartFile, start, -1) };
            var queue = new Queue<(int File, int Index, int Type)>([(StartFile, start, -1)]);
            while (queue.TryDequeue(out var n))
            {
                if (!reached.TryGetValue((n.File, n.Index), out var set)) reached[(n.File, n.Index)] = set = new();
                set.Add((h, n.Type));
                foreach (var m in GetNext(files, n.File, n.Index, h, n.Type))
                    if (seen.Add(m)) queue.Enqueue(m);
            }
        }
        var result = new SortedDictionary<(int, int), SortedSet<(int, int)>>();
        for (int f = FirstFile; f <= LastFile; f++)
            foreach (int proc in files[f].ProcStart.Keys)
            {
                int i = files[f].ProcIndex(proc);
                result[(f, proc)] = i >= 0 && reached.TryGetValue((f, i), out var set) ? set : new();
            }
        return result;
    }

    // The talk each procedure runs in (lowest code nibble, then type; a procedure no talk reaches gets the talk of its
    // file's first reached one, file 40 the first talk) and the setup of each talk used: a demon of that code (or of
    // code - 5 with a hero below its level) in an encounter row, the dungeon warp arrival on that row and the roll that
    // picks it (D1EncEnmGet: row entry rand & 15). Rows whose demons cover the most codes win.
    // TABLES: demons.tsv, encounter_tables.tsv, encounter_areas.tsv and maps.tsv rows.
    public static (List<Setup> Setups, SortedDictionary<(int File, int Proc), int> Talks) Find(Dictionary<int, Script> files,
        List<Dictionary<string, string>>[] tables)
    {
        var reaches = FindReaches(files);
        var demons = new Dictionary<int, (int Race, int Level, int Ext)>();
        foreach (var r in tables[0])
            if (r["record"].Length >= 52)
                demons[int.Parse(r["id"])] = (int.Parse(r["race"]), int.Parse(r["level"]), Convert.ToInt32(r["record"].Substring(50, 2), 16));
        var rows = tables[1].ToDictionary(r => int.Parse(r["row"]), r => r["demon_ids"].Split(',').Select(int.Parse).ToArray());
        var cellRows = new Dictionary<(int, int), int>();
        foreach (var r in tables[2].Where(r => r["kind"] == "3d"))
            cellRows[(int.Parse(r["x"].Split('-')[0]) / 4, int.Parse(r["y"].Split('-')[0]) / 4)] = int.Parse(r["enm_row"]);
        var rowLocations = new Dictionary<int, (int Map, int X, int Y, int Dir)>();
        foreach (var r in tables[3].Where(r => r["kind"] == "dng_warp" && r["scene"] == "1"))
        {
            int x = int.Parse(r["x"]), y = int.Parse(r["y"]);
            if (cellRows.TryGetValue((x / 4, y / 4), out int row)) rowLocations.TryAdd(row, (int.Parse(r["map"]), x, y, int.Parse(r["dir"])));
        }
        int Cover(int row) => rows[row].Where(demons.ContainsKey).Select(d => demons[d].Ext >> 4).Distinct().Count();
        Setup? GetSetup(int h, int type)
        {
            var best = rowLocations.Keys.OrderByDescending(Cover).ThenBy(r => r)
                .SelectMany(row => rows[row].Select((d, roll) => (row, roll, d)))
                .Where(c => demons.TryGetValue(c.d, out var dm) && dm.Race >= RaceTalkMin)
                .Select(c => (c.row, c.roll, c.d, dm: demons[c.d], shifted: demons[c.d].Ext >> 4 != h))
                .Where(c => c.dm.Ext >> 4 == h || (h >= 5 && h < 10 && c.dm.Ext >> 4 == h - 5 && c.dm.Level >= 2))
                .OrderBy(c => c.shifted).FirstOrDefault(c => c.dm.Level > 0);
            if (best.dm.Level == 0) return null;
            var (map, x, y, d) = rowLocations[best.row];
            return new Setup(best.dm.Ext + (best.shifted ? CodeShift : 0), type, best.d, best.dm.Level - (best.shifted ? 1 : 0), best.row, best.roll, map, x, y, d);
        }
        var setups = new List<Setup>();
        var setupIndex = new Dictionary<(int, int), int>();
        int GetIndex((int Code, int Type) talk)
        {
            if (setupIndex.TryGetValue(talk, out int k)) return k;
            var s = GetSetup(talk.Code, Math.Max(0, talk.Type));
            if (s == null) return -1;
            setups.Add(s.Value);
            return setupIndex[talk] = setups.Count - 1;
        }
        var talks = new SortedDictionary<(int File, int Proc), int>();
        foreach (var (key, set) in reaches)
            foreach (var talk in set)
                if (GetIndex(talk) is int k and >= 0) { talks[key] = k; break; }
        foreach (var (key, _) in reaches.Where(r => !talks.ContainsKey(r.Key)).ToList())
        {
            var first = talks.Where(t => t.Key.File == key.File).Select(t => (int?)t.Value).FirstOrDefault();
            talks[key] = first ?? GetIndex((0, 0));
        }
        return (setups, talks);
    }
}

// Window branches: per yes/no or choice window that a procedure reaches by falling through from its start, one id
// FILE:PROC:ANSWERS per outcome, ANSWERS the answers of the windows before it ('n' falls through, in field files the
// answers of the path to the window) and the outcome ('y', 'n' or the option digit). Field files: 5C yes/no, 49 choice; talk files (mode 999): 5B yes/no, 5C select.
static class Branches
{
    static bool IsYesNo(bool talk, int op) => op == (talk ? 0x5B : 0x5C);
    static bool IsChoice(bool talk, int op) => op == (talk ? 0x5C : 0x49);

    // Commands after which the script does not go on with the next one.
    static bool IsStop(bool talk, int op) => talk
        ? op is 0x43 or 0x57 or 0x59 or 0x5C or 0x5E or 0x64
        : op is 0x2E or 0x30 or 0x3E or 0x43 or 0x49 or (>= 0x16 and <= 0x1F);

    // One branch id: the answers before the window, the outcome, and in field files the path the solver finds from
    // the procedure's start to the window (bits, item, partners and rolls the checks before it need), else null.
    public record Branch(int File, int Proc, string Prefix, string Outcome, BossPath? Path)
    {
        public string Id => $"{File}:{Proc}:{Prefix}{Outcome}";
    }

    public static IEnumerable<Branch> Find(Dictionary<int, Script> files)
    {
        foreach (var (file, s) in files.OrderBy(f => f.Key))
        {
            bool talk = file >= TalkScripts.FirstFile && file <= TalkScripts.LastFile;
            foreach (var (proc, _) in s.ProcStart.OrderBy(p => p.Key))
            {
                string answers = "";
                for (int i = s.ProcIndex(proc); i >= 0 && i < s.Code.Count && s.Code[i].Proc == proc; i++)
                {
                    int op = s.Code[i].Op;
                    if (IsYesNo(talk, op) || IsChoice(talk, op))
                    {
                        BossPath? path = null;
                        string prefix = answers;
                        if (!talk && PathSolver.Solve(s, proc, s.Code[i].Pc, s.Code[i].Pc) is { Found: true } p)
                        {
                            path = p;
                            prefix = p.Answers;
                        }
                        if (IsYesNo(talk, op))
                        {
                            yield return new(file, proc, prefix, "y", path);
                            yield return new(file, proc, prefix, "n", path);
                        }
                        else
                            for (int k = 0; k <= s.Arg(i, 0) && k < 8; k++)
                                yield return new(file, proc, prefix, k.ToString(), path);
                    }
                    if (IsYesNo(talk, op)) answers += "n";
                    if (IsStop(talk, op)) break;
                }
            }
        }
    }

    public static IEnumerable<string> GetIds(Dictionary<int, Script> files) => Find(files).Select(b => b.Id).Distinct();

    // Paths that need more than a new game gives, once per (file, proc, answers before the window).
    public static List<Branch> GetSetups(Dictionary<int, Script> files) =>
        Find(files).Where(b => b.Path is { } p && (p.Bits.Count > 0 || p.Item >= 0 || p.Partners != 0 || p.Align != 0 ||
            p.Level > 0 || p.Stock.Count > 0 || p.Room || p.Rolls != "" || p.Fights != 0 || p.Returns != 0))
        .DistinctBy(b => (b.File, b.Proc, b.Prefix)).ToList();
}

// Room walks (one id per dungeon map, `sweep ids rooms`): the driver's trigger list from map_events.tsv.
static class Rooms
{
    static readonly string[] Kinds = ["dng_step", "dng_sign", "dng_message", "dng_dir", "dng_room"];

    public static List<(int Map, int X, int Y, int Kind)> GetTriggers(List<Dictionary<string, string>> events, Dictionary<int, int> placeMaps) =>
        events
            .Where(r => r["scene"] == "1" && Array.IndexOf(Kinds, r["kind"]) >= 0 && r["tile"] != "" && placeMaps.ContainsKey(int.Parse(r["tile"])))
            .Select(r => (placeMaps[int.Parse(r["tile"])], int.Parse(r["x"]), int.Parse(r["y"]), Array.IndexOf(Kinds, r["kind"])))
            .Distinct().ToList();
}

static class Menus
{
    // Field menu (Camp_Create, overlay 1): COMP MAGIC ITEM EQUIP STATUS CHANGE, and the rows a tab's list may have
    // before the party or COMP list (COMP: summon to auto recover).
    public const int CampTabs = 6, CampRows = 8;
    // System menu (bootSysMenuOpenWindow): quit to title, restart, config.
    public const int SysMenuRows = 3;
}
