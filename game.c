// 方块挖掘场的 WASM 模块：地形、动态区块、方块读写、天空光与方块光、区块段网格、射线检测
// 编译：zig cc -target wasm32-freestanding -O3 -mbulk-memory -nostdlib -Wl,--no-entry -Wl,-z,stack-size=16384 -o game.wasm game.c
#include <wasm_simd128.h>
typedef unsigned char u8; typedef unsigned int u32;
#define EXPORT(n) __attribute__((export_name(#n))) n
// 世界在水平方向没有边界，只有玩家周围的区块在内存里；高度和原版一样是 y = -64 到 319，共 384 格
// 每个载入的区块占一个槽位，竖直分 24 段；格子编号 = 槽位 * CHUNK + (y + 64) * 256 + (z & 15) * 16 + (x & 15)，再除以 4096 就是段编号
// 每段的方块、天空光、方块光各指向一页 4096 字节；全是空气、全亮、全黑的段共用几张固定的页，要改时才换成自己的
enum { MINY = -64, TALL = 384, SEC = 16, NY = TALL / SEC, CHUNK = 256 * TALL, SLOTS = 4500, SECTIONS = SLOTS * NY, TABLE = 256, SOLID = 255,
       PERIOD = 384 };   // 网格顶点的 x、z 对 384 个区块（6144 格，也是云图的周期）取余，离原点再远也不丢精度
// 方块编号：1-7、9-14、48-49 是不透明方块；8 橡树树苗（不挡光、没有碰撞）；15 和 50 橡树树叶（有碰撞、透光但每格减 1）；
// 16-24 水，32-40 熔岩（加 0 是源头，1-7 越来越浅，8 是下落的）；48、49 是横放的原木；
// 51 玻璃（有碰撞，完全透光）；52 海绵、53 湿海绵；
// 54-69 羊毛；70 蒲公英、71 虞美人、72 红色蘑菇、73 棕色蘑菇（和树苗一样不挡光、没有碰撞，棕色蘑菇发出 1 级光）；74 金块；
// 100 铁块、101 苔石、102 TNT、103 红砖块、104 书架；105 平滑石头台阶（下半格）、106 上半格、107 两块叠成的整格；
// 108 黑曜石；110 立着的火把、111-114 墙上的火把（朝北南西东）：没有碰撞、不挡光，发出 14 级光；109 钻石矿石、115 钻石块；130-141 箱子（朝北南西东；单个、大箱子左半、右半各四个）：有碰撞、不挡光，网格在 JS 里画；120 火：没有碰撞、发出 15 级光，可以被别的方块顶掉；
// 142-149 耕地（加上湿度 0-7）：高 15/16，挡光的方式和下半格台阶一样，露天的光穿过时减 1；150-157 小麦（加上生长阶段 0-7）；158-161 熔炉（朝北南西东），162-165 烧着的熔炉，发出 13 级光；
// 117 红石矿石、118 亮着的红石矿石（发出 9 级光）、119 刷怪笼（有碰撞，透光但每格减 1）；
// 200-214 是状态很多的方块：编号只说是哪一种，状态（0-255）存在另一页里。对外的编号是 512 + (种类 - 200) * 256 + 状态：
//   200 圆石楼梯（加 40 是红砖、加 80 是石砖）、201 橡木楼梯（朝向 + 倒着 4 + 形状 * 8：直、内左、内右、外左、外右）；202 铁门（和橡木门一样，0-15 下半、16-23 上半），32-63 橡木活板门（朝向 + 靠上半格 4 + 开着 8 + 通着电 16），64-95 活塞（朝下上北南西东 + 伸出 8 + 黏性 16）、96-111 活塞头（朝向 + 黏性 8），112-127 橡木栅栏门（朝向 + 开着 4 + 通着电 8），128-143 玻璃板、144-159 铁栏杆（北 1 南 2 西 4 东 8 连着）；
//   203 拉杆、204 石头按钮（0-3 墙上，4-7 地上，8-11 顶上，都加朝向；拉下、按下加 16）；205 石头压力板、206 橡木压力板（1 = 压下）；
//   207 亮着、208 灭了的红石火把（0 立着，1-4 墙上；亮着发出 7 级光）；209-214 红石粉（信号 0-15 + 16 * 四边连法，北南西东各 0 不连、1 连、2 往上爬，逢三进一）
//   215 雪（层数 - 1）、216 仙人掌、217 甘蔗（长了几次，0-15）、218 橡木栅栏（北 1 + 南 2 + 西 4 + 东 8 连着）：碰撞高 1.5 格
//   219 起编号虽然排在后面，却是普通的整块，网格也在这里画：219 荧石、220 南瓜、221-224 南瓜灯（朝北南西东）
//   225 下界传送门（0 沿 x、1 沿 z）：没有碰撞，发出 11 级光，挖不动
//   226 青金石块、227 青金石矿石、228 砂岩（状态不是 0 时是别的整块：1-3 石砖、苔石砖、裂纹石砖，4-8 虫蚀的石头、圆石、三种石砖，9 西瓜，10、11 叠成整格的红砖、石砖台阶，64、128、192 起是棕色蘑菇、红色蘑菇、蘑菇柄，低 6 位是哪几面露着里面）、229 音符盒（音高 0-24，通着电加 32）、230-235 发射器（朝北南西东上下，状态 1 = 触发过了）、
//   236-238 白桦原木、239-241 云杉原木（竖着、沿 x、沿 z）、242 白桦树叶、244 云杉树叶（加 1 是玩家放的）、246 蛋糕（吃了几口 0-6）
//   247 圆石、橡木、砂岩、石头台阶（材料 * 2 + 上半格 1），248-251 它们叠成的整格（和对应的整块一样画）、252 红石中继器（朝向 + 延迟 * 4 + 亮着 16 + 锁住 32，高 2/16），253 床（朝向 + 床头 4 + 有人睡 8 + 颜色 * 16，高 9/16，外侧两条腿）
//   254 几样没有碰撞的零碎：0 白桦树苗、1 云杉树苗、2 蜘蛛网、16-29 动力铁轨、32-45 探测铁轨（走向 0-5 + 通着电 8）、48 正被活塞推着走的方块（碰撞另外交进来，见 extra）、64-95 藤蔓（贴着北 1 南 2 西 4 东 8 上 16）、96-107 南瓜茎、112-123 西瓜茎（长了几级 0-7，8-11 连着北南西东的果实）
// 78 下界岩、79 灵魂沙（看着是整块，碰撞高 14/16）
// 121 冰（有碰撞、半透明，光穿过时减 1，网格在 JS 里画）、122 雪块、123 黏土；124 枯萎的灌木（画网格时另外用来表示上面盖着雪的草方块）、125 矮草丛：和花一样没有碰撞、不挡光
// 80-95 立着的告示牌、96-99 墙上的告示牌（朝北南西东）：没有碰撞、不挡光，流体进不来
enum { GRASS = 1, BEDROCK = 6, SAPLING = 8, LEAVES = 15, WATER = 16, LAVA = 32, FLUID_END = 48, PLACED_LEAVES = 50, GLASS = 51,
       DANDELION = 70, POPPY = 71, RED_MUSHROOM = 72, BROWN_MUSHROOM = 73, SIGN = 80, WALL_SIGN = 96, SIGN_END = 100, SLAB = 105, SLAB_TOP = 106, SLAB_FULL = 107, TORCH = 110, TORCH_END = 115, LADDER = 126, FIRE = 120, DOOR = 166, DOOR_UP = 182, RAIL = 190, RAIL_END = 200, DIAMOND_ORE = 109, CHEST = 130, CHEST_END = 142, FARM = 142, CROP = 150, CROP_END = 158, RED_ORE = 117, LIT_ORE = 118, CAGE = 119, ICE = 121, SNOW_BLOCK = 122, CLAY = 123, SNOWY = 124, DEAD_BUSH = 124, SHORT_GRASS = 125, WIDE = 200, WIDE_END = 255, MISC = 254, BED = 253, SLABS = 247, DSLAB = 248, REPEATER = 252, LAPIS_ORE = 227, SANDSTONE = 228, SAND = 9, BIRCH_LEAVES = 242, SPRUCE_LEAVES = 244, CAKE = 246, PORTAL = 225, NETHERRACK = 78, GRAVEL = 10, CUBES = 219, GLOWSTONE = 219, PUMPKIN = 220, JACK = 221, SOUL_SAND = 79, WIRE_END = 215, SNOW = 215, CACTUS = 216, CANE = 217, FENCE = 218, STAIR = 200, STAIR_END = 202, IRON_DOOR = 202, LEVER = 203, BUTTON = 204, PLATE = 205, RED_TORCH = 207, WIRE = 209, LIT_FURNACE = 162, FURNACE_END = 166 };
enum { CLEAN = 0, DIRTY_LIGHT = 1, DIRTY_BLOCK = 2 };   // 段状态：只有光照变了 / 方块变了（要在当帧重建）
enum { QUEUE = 1 << 18, TOUCHED = 1 << 18, HASH = 1 << 19 };

extern u8 __heap_base;
typedef u8 Page[4096];
static Page noLight, fullLight, wall;       // 固定的页：全 0（空气、没有光）、全 15（露天）、全 255（实心）
static u8 *pageTable[3][SECTIONS];            // 方块、天空光、方块光
#define blockPage pageTable[0]
#define skyPage pageTable[1]
#define glowPage pageTable[2]
static u32 pageStamp[3][SECTIONS], stampNow;   // 每页内容的版本号，内容一变就换一个从没用过的；0 = 指着固定的页
static unsigned short openCells[SECTIONS], ticky[SECTIONS], loose[SECTIONS];   // 每段里不是完全挡光的、会随机刻的、网格在 JS 里生成的方块各有几个
static u8 *spare;                           // 空闲页连成一串，每页开头存下一页
static int spareCount;
static u8 dirty[SECTIONS], dirtyChunk[SLOTS];
static unsigned short sight[SECTIONS][4];   // 从哪面进来能从哪面出去，按视线朝哪边分开记，见 trace
static u8 shown[SECTIONS], drawable[SECTIONS];   // shown：这一帧看得到；drawable：有东西可画（JS 填）
static short table[TABLE * TABLE], links[SLOTS][4];   // links：东、西、南、北的相邻槽位，-1 = 没有载入
static int slotX[SLOTS], slotZ[SLOTS];
static double state[15];   // 0-2 位置, 3 竖直速度, 4 着地, 5 命中, 6-8 命中方块, 9-11 放置位置, 12-13 水平速度, 14 玩家身高
static struct Vertex { float x, y, z; u32 info; } mesh[SEC * SEC * SEC * 24], packed[SEC * SEC * SEC * 24];   // 每面四个顶点；packed：按组排好的
static u8 area[80 * 80 * 208], fresh[CHUNK], freshExt[CHUNK];   // 生成地形用的草稿；做好的一整个区块
static u32 queue[QUEUE], touched[TOUCHED], known[HASH];   // known：touched 里已有哪些格子（散列表，存编号 + 1）
static u8 level[QUEUE], before[TOUCHED];
static int head, tail, touchedCount, lit;

static inline int fluid(int b) { return b >= WATER && b < FLUID_END; }
static inline int hot(int b) { return b >= LAVA && b < FLUID_END; }
static inline int leafy(int b) { return b == LEAVES || b == PLACED_LEAVES || (b >= BIRCH_LEAVES && b < CAKE); }
static inline int crop(int b) { return b >= CROP && b < CROP_END; }
static inline int farm(int b) { return b >= FARM && b < CROP; }
static inline int plant(int b) { return b == SAPLING || b == DEAD_BUSH || b == SHORT_GRASS || (b >= DANDELION && b <= BROWN_MUSHROOM) || crop(b); }
static inline int sign(int b) { return b >= SIGN && b < SIGN_END; }
static inline int torch(int b) { return b >= TORCH && b < TORCH_END; }
static inline int rail(int b) { return b >= RAIL && b < RAIL_END; }
// 贴着一条边的薄板：梯子、门。126-129 梯子（朝北南西东）；166-181 门的下半（朝向 + 开着 4 + 合页在右 8），182-189 门的上半（板子朝哪边 + 贴图反过来 4）；190-199 铁轨
static inline int panel(int b) { return (b >= LADDER && b < LADDER + 4) || (b >= DOOR && b < RAIL); }
static inline int wide(int b) { return (b >= WIDE && b < CUBES) || b == PORTAL || b == CAKE || b == SLABS || b == REPEATER || b == BED || b == MISC; }
static inline int stair(int b) { return b >= STAIR && b < STAIR_END; }
static inline int thin(int b) { return plant(b) || sign(b) || torch(b) || rail(b) || (b >= LEVER && b < WIRE_END) || b == SNOW || b == CANE || b == PORTAL || b == MISC; }   // 雪虽然有碰撞，别的地方都按薄的算
static inline int chest(int b) { return b >= CHEST && b < CHEST_END; }
static inline int emits(int b) { return hot(b) || b == FIRE || b == GLOWSTONE || (b >= JACK && b < PORTAL) ? 15 : b == PORTAL ? 11 : torch(b) ? 14 : b >= LIT_FURNACE && b < FURNACE_END ? 13 : b == LIT_ORE ? 9 : b == RED_TORCH ? 7 : b == BROWN_MUSHROOM; }   // 方块自己发的光
static inline int solid(int b) { return b && !thin(b) && !fluid(b) && b != FIRE; }          // 有碰撞
static inline int halved(int b) { return b == SLAB || b == SLAB_TOP; }            // 只占半格
static inline int low(int b) { return b == SLAB || farm(b); }                       // 底面是整面，顶面不到顶
static inline int opaque(int b) { return solid(b) && !leafy(b) && b != GLASS && !halved(b) && !farm(b) && !chest(b) && !panel(b) && !wide(b) && b != CAGE && b != ICE; }                  // 完全挡光
static inline int dims(int b) { return fluid(b) || leafy(b) || farm(b) || b == CAGE || b == ICE; }                     // 露天的光穿过时也要减 1
// 区块所在的槽位，没有载入时是 -1
static inline int slotOf(int cx, int cz) {
  int s = table[(cz & (TABLE - 1)) * TABLE + (cx & (TABLE - 1))];
  return s >= 0 && slotX[s] == cx && slotZ[s] == cz ? s : -1;
}
static inline int at(int x, int y, int z) {   // 不在载入的范围里时是 -1
  if ((u32)(y - MINY) >= TALL) return -1;
  int s = slotOf(x >> 4, z >> 4);
  return s < 0 ? -1 : s * CHUNK + (y - MINY) * 256 + (z & 15) * 16 + (x & 15);
}
static inline int blockOf(int i) { return blockPage[i >> 12][i & 4095]; }
static inline int block(int x, int y, int z) { int i = at(x, y, z); return i < 0 ? 0 : blockOf(i); }
static inline int ticks(int b) { return b == GRASS || b == LEAVES || b == SAPLING || b == RED_MUSHROOM || b == BROWN_MUSHROOM || farm(b) || crop(b) || hot(b) || b == LIT_ORE || b == ICE || (b >= SNOW && b <= CANE) || b == PORTAL || b == BIRCH_LEAVES || b == SPRUCE_LEAVES || b == MISC; }
static inline int inJs(int b) { return fluid(b) || plant(b) || torch(b) || panel(b) || rail(b) || wide(b) || b == ICE || b == FIRE; }
static u8 *extPage[SECTIONS];   // 200-214 号方块的状态，一段里有这种方块时才单独占一页
static inline int extOf(int i) { return extPage[i >> 12][i & 4095]; }
static inline int dimsAt(int b, int i) { return dims(b) || (b == MISC && extOf(i) == 2); }   // 蜘蛛网也挡一点天光
static inline int wideOf(int i) { int b = blockOf(i); return b < WIDE || b >= WIDE_END ? b : 512 + (b - WIDE) * 256 + extOf(i); }

// ---- 页 ----
static inline int fixed(const u8 *p) { return p < &__heap_base; }
static u8 *newPage(const u8 *from) {
  if (!spare) return 0;
  u8 *p = spare;
  spare = *(u8 **)p; spareCount--;
  __builtin_memcpy(p, from, 4096);
  return p;
}
static void freePage(u8 *p) { if (!fixed(p)) { *(u8 **)p = spare; spare = p; spareCount++; } }
// 改一格；共用的页先复制一份。没有空闲页时不改（JS 每刻都会先留出足够的页）
static inline void put(u8 **pages, int i, u8 v) {
  u8 **p = &pages[i >> 12];
  if (fixed(*p)) { u8 *own = newPage(*p); if (!own) return; *p = own; }
  (*p)[i & 4095] = v;
  (&pageStamp[0][0])[p - &pageTable[0][0]] = ++stampNow;   // 三张表连在一起，编号也是连着的
}
// 一段的内容收进页里：和固定的页完全相同就共用
static u8 *keep(const u8 *from) {
  int first = from[0];
  if (first == 0 || first == 15 || first == SOLID) {
    int i = 1;
    while (i < 4096 && from[i] == first) i++;
    if (i == 4096) return first == 0 ? noLight : first == 15 ? fullLight : wall;
  }
  u8 *p = newPage(from);
  return p ? p : noLight;
}
static void stamp(int L, int sec) { pageStamp[L][sec] = fixed(pageTable[L][sec]) ? 0 : ++stampNow; }
int EXPORT(stamp_ptr)(void) { return (int)pageStamp; }
int EXPORT(spare_pages)(void) { return spareCount; }
// 再要 n 页内存；要不到返回 0
int EXPORT(more_pages)(int n) {
  u32 old = __builtin_wasm_memory_grow(0, (n * 4096 + 65535) / 65536);
  if (old == (u32)-1) return 0;
  for (u8 *p = (u8 *)(old * 65536u), *end = (u8 *)(__builtin_wasm_memory_size(0) * 65536u); p < end; p += 4096) freePage(p);
  return 1;
}
static inline int toInt(double v) { return __builtin_fabs(v) < 2147483648.0 ? (int)v : (int)0x80000000; }
static inline int floorInt(double v) { return toInt(__builtin_floor(v)); }

int EXPORT(world_ptr)(void) { return (int)blockPage; }
int EXPORT(ext_ptr)(void) { return (int)extPage; }
int EXPORT(light_ptr)(void) { return (int)skyPage; }
int EXPORT(glow_ptr)(void) { return (int)glowPage; }
int EXPORT(ticky_ptr)(void) { return (int)ticky; }
int EXPORT(loose_ptr)(void) { return (int)loose; }
int EXPORT(fresh_ptr)(void) { return (int)fresh; }
int EXPORT(fresh_ext_ptr)(void) { return (int)freshExt; }
static int withExt;
void EXPORT(use_ext)(int on) { withExt = on; }   // 下一个载入的区块带状态（建筑里的石砖）
int EXPORT(dirty_chunk_ptr)(void) { return (int)dirtyChunk; }
int EXPORT(dirty_ptr)(void) { return (int)dirty; }
int EXPORT(mesh_ptr)(void) { return (int)packed; }
int EXPORT(state_ptr)(void) { return (int)state; }
int EXPORT(table_ptr)(void) { return (int)table; }
int EXPORT(slot_x_ptr)(void) { return (int)slotX; }
int EXPORT(slot_z_ptr)(void) { return (int)slotZ; }
int EXPORT(area_ptr)(void) { return (int)area; }
int EXPORT(slot_limit)(void) { return SLOTS; }
static void shapes(void);
void EXPORT(start)(void) {
  shapes();
  __builtin_memset(fullLight, 15, 4096); __builtin_memset(wall, SOLID, 4096);
  __builtin_memset(table, 255, sizeof table);
  for (int i = 0; i < SECTIONS; i++) { blockPage[i] = glowPage[i] = extPage[i] = noLight; skyPage[i] = fullLight; }
}

// ---- 脏标记 ----
// 标记与方块范围 [x-rx, x+rx] ... 相交的段
static void mark(int x, int y, int z, int rx, int ry, int rz, u8 kind) {
  int y0 = y - ry < MINY ? 0 : y - ry - MINY, y1 = y + ry >= MINY + TALL ? TALL - 1 : y + ry - MINY;
  for (int cz = (z - rz) >> 4; cz <= (z + rz) >> 4; cz++) for (int cx = (x - rx) >> 4; cx <= (x + rx) >> 4; cx++) {
    int s = slotOf(cx, cz);
    if (s < 0) continue;
    dirtyChunk[s] = 1;
    for (int sy = y0 / SEC; sy <= y1 / SEC; sy++) { u8 *d = &dirty[s * NY + sy]; if (*d < kind) *d = kind; }
  }
}
// 顶点遮蔽会看到面前方两格、侧面一格，所以每个轴向外两格、其余方向一格
static void markBlock(int x, int y, int z) {
  u8 kind = lit ? DIRTY_BLOCK : DIRTY_LIGHT;
  mark(x, y, z, 2, 1, 1, kind); mark(x, y, z, 1, 2, 1, kind); mark(x, y, z, 1, 1, 2, kind);
}

// ---- 光照 ----
// light 是天空光：露天为 15 且竖直向下不衰减（进入流体时减 1），其余每格减 1；glow 是方块光：熔岩为 15，每格减 1。
// 天空光把不透明方块记为 255，方块光记为 0
// 方向：东 西 下 上 南 北
enum { DOWN = 2 };
static inline void push(int i, int l) { queue[tail] = i; level[tail] = l; tail = (tail + 1) & (QUEUE - 1); }
static inline int pop(int *l) { int i = queue[head]; *l = level[head]; head = (head + 1) & (QUEUE - 1); return i; }
static inline int neighbor(int i, int k) {   // 没有邻格时返回 -1
  int n;
  switch (k) {
    case 0: if ((i & 15) != 15) return i + 1; n = links[i / CHUNK][0]; return n < 0 ? -1 : n * CHUNK + i % CHUNK - 15;
    case 1: if (i & 15) return i - 1; n = links[i / CHUNK][1]; return n < 0 ? -1 : n * CHUNK + i % CHUNK + 15;
    case 2: return i % CHUNK >= 256 ? i - 256 : -1;
    case 3: return i % CHUNK < CHUNK - 256 ? i + 256 : -1;
    case 4: if ((i & 240) != 240) return i + 16; n = links[i / CHUNK][2]; return n < 0 ? -1 : n * CHUNK + i % CHUNK - 240;
    default: if (i & 240) return i - 16; n = links[i / CHUNK][3]; return n < 0 ? -1 : n * CHUNK + i % CHUNK + 240;
  }
}
enum { SKY = 0, GLOW = 1 };
static u8 **const LIGHTS[2] = { skyPage, glowPage };
static inline int lightOf(int L, int i) { return LIGHTS[L][i >> 12][i & 4095]; }
// 改一格亮度，并记下改动前的值（只记这一次更新碰到的格子，每格只记第一次）
static inline void setLight(int L, int i, u8 v) {
  if (lit && touchedCount < TOUCHED) {
    u32 h = (u32)i * 2654435761u >> 13;
    while (known[h] && known[h] != (u32)i + 1) h = (h + 1) & (HASH - 1);
    if (!known[h]) { known[h] = i + 1; touched[touchedCount] = i; before[touchedCount++] = lightOf(L, i); }
  }
  put(LIGHTS[L], i, v);
}
// 不靠邻格就有的亮度：世界顶层的天空光，或会发光的方块
static inline int source(int L, int i) {
  if (L == SKY) return i % CHUNK < CHUNK - 256 ? 0 : dimsAt(blockOf(i), i) ? 14 : 15;
  return emits(blockOf(i));
}
// 光从 a 往方向 k 走进 b 时，会不会被半砖贴着的那一整面挡住；上半格和下半格左右相邻时也拼成一整面
// 八分之一格的占用：第 0 位 x、第 1 位 y、第 2 位 z 各取哪一半。stairOct：楼梯的每种状态
static u8 stairOct[256];
static inline int nook(int b) { return stair(b) || b == SLABS; }   // 占用要看状态的
static inline int octs(int b, int i) { return b == SLABS ? extOf(i) & 1 ? 0xCC : 0x33 : stair(b) ? stairOct[extOf(i)] : low(b) ? 0x33 : b == SLAB_TOP ? 0xCC : 0; }
static inline int barred(int a, int b, int k, int i, int j) {
  if (nook(a) || nook(b)) {   // 两边贴着的那一面拼起来是不是满的
    static const u8 AT[6] = { 0xAA, 0x55, 0x33, 0xCC, 0xF0, 0x0F };   // 东西下上南北
    static const u8 STEP[6] = { 1, 1, 2, 2, 4, 4 };
    int p = octs(a, i) & AT[k], q = octs(b, j) & AT[k ^ 1];
    q = k == 0 || k == 3 || k == 4 ? q << STEP[k] : q >> STEP[k];
    return (p | q) == AT[k];
  }
  if (k == DOWN) return low(a) || b == SLAB_TOP;
  if (k == 3) return a == SLAB_TOP || low(b);
  return (low(a) && b == SLAB_TOP) || (a == SLAB_TOP && low(b));
}
static void spread(int L) {
  while (head != tail) {
    int l, i = pop(&l);
    l = lightOf(L, i);
    int from = blockOf(i);
    if (opaque(from) && !(L == GLOW && emits(from))) continue;   // 烧着的熔炉不透光，但自己会发光
    for (int k = 0; k < 6; k++) {
      int j = neighbor(i, k);
      if (j < 0) continue;
      int b = blockOf(j), v = L == SKY && k == DOWN && l == 15 && !dimsAt(b, j) ? 15 : l - 1;
      if (v > 0 && lightOf(L, j) < v && !opaque(b) && !barred(from, b, k, i, j)) { setLight(L, j, v); push(j, v); }
    }
  }
}
// 亮度真的变了的格子，标记看得到它的段
static void settle(int L) {
  if (touchedCount == TOUCHED) { for (int s = 0; s < SECTIONS; s++) if (!dirty[s]) dirty[s] = DIRTY_LIGHT; __builtin_memset(dirtyChunk, 1, SLOTS); }
  for (int t = 0; t < touchedCount; t++) {
    int i = touched[t], s = i / CHUNK;
    if (lightOf(L, i) != before[t]) mark(slotX[s] * 16 + (i & 15), (i % CHUNK >> 8) + MINY, slotZ[s] * 16 + (i >> 4 & 15), 1, 1, 1, DIRTY_LIGHT);
  }
  if (touchedCount > HASH / 8) __builtin_memset(known, 0, sizeof known);
  else for (int t = touchedCount - 1; t >= 0; t--) {   // 倒着清，找的时候前面的还在
    u32 h = (u32)touched[t] * 2654435761u >> 13;
    while (known[h] != touched[t] + 1) h = (h + 1) & (HASH - 1);
    known[h] = 0;
  }
  touchedCount = 0;
}
// 某格变了以后，只在受影响的范围内收回并重新传播
static void updateLight(int L, int p) {
  static u32 refill[QUEUE];
  int refills = 0, old = lightOf(L, p), shut = opaque(blockOf(p)), now = shut && L == SKY ? 0 : source(L, p);
  touchedCount = head = tail = 0;
  setLight(L, p, shut && L == SKY ? SOLID : now);
  if (old != SOLID && old > now) push(p, old);
  while (head != tail) {
    int l, i = pop(&l);
    for (int k = 0; k < 6; k++) {
      int j = neighbor(i, k);
      if (j < 0) continue;
      int n = lightOf(L, j);
      if (n == SOLID || !n) continue;
      int own = source(L, j);   // 收回时退到它自己发的光
      if (n > own && (n < l || (L == SKY && k == DOWN && l == 15 && n == 15))) { setLight(L, j, (u8)own); push(j, n); }
      else if (refills < QUEUE) refill[refills++] = j;
    }
  }
  for (int r = 0; r < refills; r++) {
    push(refill[r], 0);
    if (((tail - head) & (QUEUE - 1)) > QUEUE / 2) spread(L);
  }
  if (shut && now) push(p, 0);
  if (!shut) {
    push(p, 0);
    for (int k = 0; k < 6; k++) { int j = neighbor(p, k); if (j >= 0 && lightOf(L, j) && lightOf(L, j) != SOLID) push(j, 0); }
  }
  spread(L);
  settle(L);
}
// 刚载入的区块里，以及它和边上四个区块之间，亮的一侧往暗的一侧传
static void spill(int L, int s) {
  u8 *flat = L == SKY ? fullLight : noLight;
  head = tail = 0;
  for (int k = 0; k < NY; k++) {
    int sec = s * NY + k;
    // 自己和四周、下面都是露天的，或者都没有光，就不用看
    int plain = LIGHTS[L][sec] == flat && (L == GLOW || !k || skyPage[sec - 1] == flat);
    for (int n = 0; n < 4 && plain; n++) plain = links[s][n] < 0 || LIGHTS[L][links[s][n] * NY + k] == flat;
    if (plain || !openCells[sec]) continue;
    for (int i = sec << 12; i < (sec + 1) << 12; i++) {
      int l = lightOf(L, i), wake = 0;
      if (opaque(blockOf(i)) && !(L == GLOW && emits(blockOf(i)))) continue;
      for (int d = 0; d < 6; d++) {
        int j = neighbor(i, d);
        if (j < 0 || (opaque(blockOf(j)) && !(L == GLOW && emits(blockOf(j))))) continue;
        int n = lightOf(L, j);
        if (n < l - 1) wake = 1;
        else if (j / CHUNK != s && l < n - 1) push(j, n);
      }
      if (wake) push(i, l);
      if (((tail - head) & (QUEUE - 1)) > QUEUE / 2) spread(L);
    }
  }
  spread(L);
}
// 载入一个区块：方块已经写进 fresh。收进页里，算好光照，并和已经载入的邻居互相传播
void EXPORT(add_chunk)(int s, int cx, int cz) {
  static u8 sky[4096], fire[4096], roof[256];
  slotX[s] = cx; slotZ[s] = cz;
  table[(cz & (TABLE - 1)) * TABLE + (cx & (TABLE - 1))] = s;
  static const signed char SX[4] = { 1, -1, 0, 0 }, SZ[4] = { 0, 0, 1, -1 };
  for (int k = 0; k < 4; k++) { int n = links[s][k] = slotOf(cx + SX[k], cz + SZ[k]); if (n >= 0) links[n][k ^ 1] = s; }
  __builtin_memset(roof, 15, 256);
  for (int k = NY - 1; k >= 0; k--) {
    int sec = s * NY + k, open = 0, tick = 0, js = 0;
    const u8 *b = fresh + k * 4096;
    blockPage[sec] = keep(b);
    if (withExt) extPage[sec] = keep(freshExt + k * 4096);
    dirty[sec] = CLEAN;
    if (blockPage[sec] == noLight) { open = 4096; for (int i = 0; i < 4096; i++) sky[i] = roof[i & 255]; skyPage[sec] = keep(sky); glowPage[sec] = noLight; }
    else {
      for (int y = 15; y >= 0; y--) for (int c = 0; c < 256; c++) {
        int i = y * 256 + c, v = b[i], l = roof[c];
        tick += ticks(v);
        if (opaque(v)) { sky[i] = SOLID; fire[i] = emits(v); roof[c] = 0; continue; }
        if (v == SLAB_TOP) l = 0;   // 上半格挡住上面来的光
        if (l && (l < 15 || dims(v))) l--;   // 只有露天的 15 向下不衰减
        sky[i] = l; roof[c] = low(v) ? 0 : l; fire[i] = emits(v);
        open++; js += inJs(v);
      }
      skyPage[sec] = keep(sky); glowPage[sec] = keep(fire);
      dirty[sec] = DIRTY_LIGHT;
    }
    for (int q = 0; q < 4; q++) sight[sec][q] = open ? 511 : 0;
    openCells[sec] = open; ticky[sec] = tick; loose[sec] = js;
    for (int L = 0; L < 3; L++) stamp(L, sec);
  }
  dirtyChunk[s] = 1;
  lit = 1;
  spill(SKY, s); settle(SKY);
  spill(GLOW, s); settle(GLOW);
}
void EXPORT(drop_chunk)(int s) {
  short *t = &table[(slotZ[s] & (TABLE - 1)) * TABLE + (slotX[s] & (TABLE - 1))];
  if (*t == s) *t = -1;
  for (int k = 0; k < 4; k++) if (links[s][k] >= 0) links[links[s][k]][k ^ 1] = -1;
  for (int i = s * NY; i < (s + 1) * NY; i++) {
    freePage(blockPage[i]); freePage(skyPage[i]); freePage(glowPage[i]); freePage(extPage[i]);
    blockPage[i] = glowPage[i] = extPage[i] = noLight; skyPage[i] = fullLight;
    for (int L = 0; L < 3; L++) stamp(L, i);
    dirty[i] = CLEAN; drawable[i] = 0;
  }
  dirtyChunk[s] = 0;
}

// ---- 方块 ----
int EXPORT(get_block)(int x, int y, int z) { int i = at(x, y, z); return i < 0 ? 0 : wideOf(i); }
void EXPORT(set_block)(int x, int y, int z, int b) {
  int i = at(x, y, z);
  if (i < 0) return;
  int old = blockOf(i), sec = i >> 12;
  if (b >= 512) {
    int e = b & 255, was = extOf(i);
    b = WIDE + ((b - 512) >> 8);
    if (was != e) {
      if (fixed(extPage[sec])) { u8 *own = newPage(extPage[sec]); if (!own) return; extPage[sec] = own; }
      extPage[sec][i & 4095] = e;
      pageStamp[0][sec] = ++stampNow;
    }
    if (old == b) {   // 只是状态变了
      if (was == e) return;
      markBlock(x, y, z);
      if (lit && nook(b)) { updateLight(SKY, i); updateLight(GLOW, i); }
      return;
    }
  }
  if (old == (u8)b) return;
  put(blockPage, i, b);
  if (blockOf(i) != (u8)b) return;
  openCells[sec] += opaque(old) - opaque(b); ticky[sec] += ticks(b) - ticks(old); loose[sec] += inJs(b) - inJs(old);
  markBlock(x, y, z);
  if (!lit) return;
  // 不透明、半透光（流体和树叶）、空气之间变化才影响天空光；不透明或发的光有变化才影响方块光
  int was = opaque(old), now = opaque(b);
  int slab = halved(old) || halved(b) || farm(old) != farm(b) || nook(old) || nook(b);
  if (was != now || slab || dims(old) != dims(b) || old == MISC || b == MISC) updateLight(SKY, i);
  if (was != now || slab || emits(old) != emits(b)) updateLight(GLOW, i);
}
// 这一列最高的不是空气的方块在哪一层；整列都空着时是 MINY - 1
int EXPORT(top_block)(int x, int z) {
  int i = at(x, MINY + TALL - 1, z), y = MINY + TALL - 1;
  if (i < 0) return MINY - 1;
  while (y >= MINY) {
    if (blockPage[i >> 12] == noLight) { y -= 16; i -= 4096; continue; }   // 每次都从一段的最上面一层开始
    for (int k = 0; k < 16; k++, y--, i -= 256) if (blockOf(i)) return y;
  }
  return y;
}
int EXPORT(dig)(void) {
  if (state[5] == 0.0) return 0;
  int x = toInt(state[6]), y = toInt(state[7]), z = toInt(state[8]);
  int old = block(x, y, z);
  if (!old) return 0;
  set_block(x, y, z, 0);
  state[5] = 0;
  return old;
}
int EXPORT(place)(int b) {
  if (state[5] == 0.0) return 0;
  int x = toInt(state[9]), y = toInt(state[10]), z = toInt(state[11]);
  int there = block(x, y, z);
  if (at(x, y, z) < 0 || solid(there) || (thin(there) && !(there == SNOW && !extOf(at(x, y, z))))) return 0;   // 只有一层的雪能直接顶掉
    // 流体会被方块顶掉
  double px = state[0], py = state[1], pz = state[2], e = 1e-5;   // e：贴着玩家的方块不算在身体里
  if (px + 0.3 > x + e && px - 0.3 < x + 1 - e && pz + 0.3 > z + e && pz - 0.3 < z + 1 - e && py + state[14] > y + e && py < y + 1 - e) return 0;   // 不能放进玩家身体里
  set_block(x, y, z, b);
  state[5] = 0;
  return 1;
}

// ---- 地形：四层值噪声。运算顺序决定舍入，存档只记种子，所以这里不能改 ----
static inline float hash(u32 v) { v = (v >> 13 ^ v) * 1274126177u; return (float)((v & 65535) ^ v >> 16) / 65535.0f; }
static float noise(int px, int pz, float scale, u32 seed) {
  float fx = (float)px / scale, fz = (float)pz / scale;
  int ix = floorInt(fx), iz = floorInt(fz);
  fx = fx - (float)ix; fz = fz - (float)iz;
  float u = fx * fx * (3.0f - (fx + fx)), v = fz * fz * (3.0f - (fz + fz));
  u32 ax = (u32)ix * 374761393u + seed, bx = ax + 374761393u, az = (u32)iz * 668265263u, bz = az + 668265263u;
  float n00 = hash(ax + az), n10 = hash(bx + az), n01 = hash(ax + bz), n11 = hash(bx + bz);
  return u * (n11 + ((n00 - n10) - n01)) * v + ((n01 - n00) * v + ((n10 - n00) * u + n00));
}
// 在草稿里铺好一块地形（w x d 格，从 low 到 high - 1 层，y 最高位、z 次之、x 最低）：石头、草方块和基岩。lift 是整体抬高多少
// soil = 1 时按新区块的规则接着铺：草皮下 3 层泥土；sea 是水面那一层（比 low 小 = 没有水），水下的草方块变成泥土
static inline int root(int x, int y, int z, u32 s) { return hash((u32)x * 374761393u + (u32)z * 668265263u + (u32)y * 3266489917u + s) * 5.0f < (float)(5 - y); }
// 基岩：最底层铺满，往上 4 层概率为 80%、60%、40%、20%（原版的渐变）
static void bedrock(int c, int x, int z, int layer, u32 s) {
  for (int y = 0; y < 5; y++) if (root(x, y, z, s)) area[y * layer + c] = BEDROCK;
  area[c] = BEDROCK;
}
void EXPORT(terrain)(int seed, int x0, int z0, int w, int d, int low, int high, int lift, int soil, int sea) {
  static u8 crust[128 * 128];
  static short tops[128 * 128];
  u32 s = (u32)seed * 2246822519u;
  int layer = w * d, least = high;
  for (int k = 0; k < d; k++) for (int i = 0; i < w; i++) {
    int x = x0 + i, z = z0 + k, c = k * w + i;
    float h = noise(x, z, 13.0f, s + 2246822519u) * 5.0f;
    h = noise(x, z, 34.0f, s) * 14.0f + h;
    h = noise(x, z, 6.0f, s + 198677742u) * 1.5f + h;
    tops[c] = toInt(h) + 9 + lift; crust[c] = noise(x, z, 11.0f, s + 2445500261u) > 0.74f ? 2 : 1;
    if (tops[c] < least) least = tops[c];
  }
  __builtin_memset(area, 2, (least - low) * layer);
  __builtin_memset(area + (least - low) * layer, 0, (high - least) * layer);
  for (int k = 0; k < d; k++) for (int i = 0; i < w; i++) {
    int c = k * w + i, top = tops[c] - low;
    for (int y = least - low; y < top; y++) area[y * layer + c] = 2;
    area[top * layer + c] = crust[c];
    bedrock(c, x0 + i, z0 + k, layer, s);
    if (!soil) continue;
    if (area[top * layer + c] == 1) for (int y = top - 1; y >= top - 3 && y >= 1; y--) if (area[y * layer + c] == 2) area[y * layer + c] = 3;
    if (tops[c] < sea) {
      if (area[top * layer + c] == 1) area[top * layer + c] = 3;
      for (int y = top + 1; y <= sea - low; y++) area[y * layer + c] = WATER;
    }
  }
}
// 旧世界往下加的部分：-64 到 -1 层全是石头，底下是基岩
void EXPORT(depths)(int seed, int x0, int z0, int w, int d) {
  int layer = w * d;
  __builtin_memset(area, 2, layer * -MINY);
  for (int k = 0; k < d; k++) for (int i = 0; i < w; i++) bedrock(k * w + i, x0 + i, z0 + k, layer, (u32)seed * 2246822519u);
}
// 正弦，用多项式算，在哪台机器上都一样
static float wave(float a) {   // a 以半圈为单位
  a -= 2.0f * __builtin_floorf(a / 2.0f);
  float s = 1;
  if (a > 1) { a -= 1; s = -1; }
  if (a > 0.5f) a = 1 - a;
  float p = a * 3.14159265f, q = p * p;
  return s * p * (1 - q / 6 * (1 - q / 20 * (1 - q / 42 * (1 - q / 72))));
}
static u32 dice;
static inline float rnd(void) { dice += 0x6D2B79F5u; u32 t = (dice ^ dice >> 15) * (1 | dice); t ^= t + (t ^ t >> 7) * (61 | t); return (float)((t ^ t >> 14) >> 8) / 16777216.0f; }
// ---- 洞穴（地形版本 6）。噪声的种类、频率和公式按原版 1.18 起的主世界；随机数是自己的，所以同一个种子和原版的洞不一样 ----
enum { LOW = MINY, SURF_SEA = 62, TALLEST = 128 };
static int HIGH = 80, DEEP = 144;   // 一个区块的底稿：-64 到 79 层；有高山的地形（版本 15 起）到 127 层
typedef double real;
static inline real dabs(real v) { return __builtin_fabs(v); }
static inline real dfloor(real v) { return __builtin_floor(v); }
static inline real dmin(real a, real b) { return a < b ? a : b; }
static inline real dmax(real a, real b) { return a > b ? a : b; }
static inline real clampd(real v, real lo, real hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline real grade(real y, real y0, real y1, real a, real b) { return y <= y0 ? a : y >= y1 ? b : a + (b - a) * (y - y0) / (y1 - y0); }
static inline int floorDiv(int a, int b) { int q = a / b; return q * b > a ? q - 1 : q; }
static inline int modulo(int a, int b) { int r = a % b; return r < 0 ? r + b : r; }

// 每种噪声：最低的倍频、各倍频的振幅
enum { PILLAR, PILLAR_RARE, PILLAR_THICK, SPA2, SPA2_LIFT, SPA2_MOD, SPA2_THICK, SPA3A, SPA3B, SPA3_RARE, SPA3_THICK, ROUGH, ROUGH_MOD, ENTRANCE, CAVE_LAYER, CHEESE,
       NOODLE, NOODLE_THICK, RIDGE_A, RIDGE_B, AQ_WALL, AQ_FLOOD, AQ_SPREAD, AQ_LAVA, NOISES };
static const struct { int first, n; float amp[9]; } SHAPES[NOISES] = {
  { -7, 2, { 1, 1 } }, { -8, 1, { 1 } }, { -8, 1, { 1 } }, { -7, 1, { 1 } }, { -8, 1, { 1 } }, { -11, 1, { 1 } }, { -11, 1, { 1 } }, { -7, 1, { 1 } }, { -7, 1, { 1 } }, { -11, 1, { 1 } }, { -8, 1, { 1 } },
  { -5, 1, { 1 } }, { -8, 1, { 1 } }, { -7, 3, { 0.4f, 0.5f, 1 } }, { -8, 1, { 1 } }, { -8, 9, { 0.5f, 1, 2, 1, 2, 1, 0, 2, 0 } },
  { -8, 1, { 1 } }, { -8, 1, { 1 } }, { -7, 1, { 1 } }, { -7, 1, { 1 } }, { -3, 1, { 1 } }, { -7, 1, { 1 } }, { -5, 1, { 1 } }, { -1, 1, { 1 } } };
static struct Octave { real x, y, z, freq, amp; u8 perm[256]; } octaves[80];
static struct { int from, to; } spans[NOISES];

static struct Dice { u32 n; } die;
static inline u32 roll(struct Dice *d) { d->n += 0x6D2B79F5u; u32 t = (d->n ^ d->n >> 15) * (1 | d->n); t ^= t + (t ^ t >> 7) * (61 | t); return t ^ t >> 14; }
static inline float chance(struct Dice *d) { return (float)(roll(d) >> 8) / 16777216.0f; }
static inline int pick(struct Dice *d, int n) { return (int)(chance(d) * (float)n); }
static inline u32 blend(u32 a, u32 b, u32 c, u32 salt) {
  u32 n = a * 0x4F9939F5u ^ b * 0x1EF1565Bu ^ c * 0x9E3779B1u ^ salt * 0x297A2D39u;
  n = (n ^ n >> 15) * 0x2C1B3C6Du; n = (n ^ n >> 12) * 0x297A2D39u; return n ^ n >> 15;
}

static real slopeOf(int h, real x, real y, real z) {
  h &= 15;
  real u = h < 8 ? x : y, v = h < 4 ? y : h == 12 || h == 14 ? x : z;
  return (h & 1 ? -u : u) + (h & 2 ? -v : v);
}
static inline real ease(real t) { return t * t * t * (t * (t * 6 - 15) + 10); }
static inline real mixd(real t, real a, real b) { return a + t * (b - a); }
static real perlin(const struct Octave *o, real x, real y, real z) {
  x += o->x; y += o->y; z += o->z;
  real fx = dfloor(x), fy = dfloor(y), fz = dfloor(z);
  int X = (int)(long long)fx & 255, Y = (int)(long long)fy & 255, Z = (int)(long long)fz & 255;
  x -= fx; y -= fy; z -= fz;
  const u8 *p = o->perm;
#define P(i) p[(i) & 255]
  int a = P(X) + Y, b = P(X + 1) + Y, aa = P(a) + Z, ab = P(a + 1) + Z, ba = P(b) + Z, bb = P(b + 1) + Z;
  real u = ease(x), v = ease(y), w = ease(z);
  return mixd(w, mixd(v, mixd(u, slopeOf(P(aa), x, y, z), slopeOf(P(ba), x - 1, y, z)), mixd(u, slopeOf(P(ab), x, y - 1, z), slopeOf(P(bb), x - 1, y - 1, z))),
    mixd(v, mixd(u, slopeOf(P(aa + 1), x, y, z - 1), slopeOf(P(ba + 1), x - 1, y, z - 1)), mixd(u, slopeOf(P(ab + 1), x, y - 1, z - 1), slopeOf(P(bb + 1), x - 1, y - 1, z - 1))));
#undef P
}
static real noise3(int kind, real x, real y, real z) {   // 原版 NormalNoise：两份倍频噪声叠加
  real sum = 0;
  for (int i = spans[kind].from; i < spans[kind].to; i++) { const struct Octave *o = &octaves[i]; sum += o->amp * perlin(o, x * o->freq, y * o->freq, z * o->freq); }
  return sum;
}
static inline real mapped(int kind, real x, real y, real z, real from, real to) { return (from + to) / 2 + (to - from) / 2 * noise3(kind, x, y, z); }

static int caveSeed;
// ---- 底稿缓存：每个区块挖好洞、灌好水的样子，周围 5x5 个区块都要用到 ----
static u8 *drafts;              // side x side 份，每份 256 * DEEP 格
static u32 draftBytes;   // 底稿一共占多少
static int side, *draftX, *draftZ;
static struct Pool { int gx, gy, gz, ok, x, y, z, level, lava; } pools[4096];
static u32 heap(u32 bytes) {
  u32 old = __builtin_wasm_memory_grow(0, (bytes + 65535) / 65536);
  return old == (u32)-1 ? 0 : old * 65536;
}
// 换了视距：缓存至少要有 n x n 份。旧的还给页池。返回 1 表示内存搬过家
int EXPORT(cave_cache)(int n) {
  if (n < side) n = side;
  u32 cells = (u32)n * n, need = cells * 256 * DEEP;
  if (n == side && need <= draftBytes) return 0;
  u32 p = heap(need + cells * 8);
  if (!p) return 0;
  if (drafts) for (u8 *q = drafts, *end = drafts + draftBytes; q + 4096 <= end; q += 4096) freePage(q);
  side = n; draftBytes = need; drafts = (u8 *)p; draftX = (int *)(p + need); draftZ = draftX + cells;
  for (u32 i = 0; i < cells; i++) draftX[i] = 0x7FFFFFFF;
  return 1;
}
void EXPORT(cave_seed)(int seed) {
  caveSeed = seed;
  int k = 0;
  for (int n = 0; n < NOISES; n++) {
    int first = 99, last = 0, count = SHAPES[n].n;
    for (int i = 0; i < count; i++) if (SHAPES[n].amp[i] != 0) { if (first == 99) first = i; last = i; }
    real scale = 1.0 / 6 / (0.1 * (1 + 1.0 / (last - first + 1)));
    spans[n].from = k;
    for (int half = 0; half < 2; half++) for (int i = 0; i < count; i++) {
      if (SHAPES[n].amp[i] == 0) continue;
      struct Octave *o = &octaves[k++];
      struct Dice d = { blend(seed, n, half * 16 + i, 0x77) };
      real f = 1;
      for (int e = SHAPES[n].first + i; e < 0; e++) f /= 2;
      o->freq = half ? f * 1.0181268882175227 : f;
      o->amp = scale * SHAPES[n].amp[i] * (real)(1 << (count - 1)) / (real)((1 << count) - 1) / (real)(1 << i);
      o->x = chance(&d) * 256.0; o->y = chance(&d) * 256.0; o->z = chance(&d) * 256.0;
      for (int j = 0; j < 256; j++) o->perm[j] = j;
      for (int j = 0; j < 256; j++) { int s = j + pick(&d, 256 - j); u8 t = o->perm[j]; o->perm[j] = o->perm[s]; o->perm[s] = t; }
    }
    spans[n].to = k;
  }
  for (int i = 0; i < side * side; i++) draftX[i] = 0x7FFFFFFF;
  for (int i = 0; i < 4096; i++) pools[i].ok = 0;
}

int EXPORT(surface_at)(int x, int z);
// ---- 生物群系（地形版本 12 起）：温度、湿度、侵蚀度三张慢慢变化的图，按原版 1.18 起的表格挑。没有丛林、黑森林这些，用相近的代替 ----
enum { PLAINS, FOREST, BIRCH_FOREST, TAIGA, SNOWY_PLAINS, SNOWY_TAIGA, DESERT, SAVANNA, SWAMP, OCEAN = 10, RIVER, FROZEN_RIVER, BEACH, HILLS };
static int biomes;   // 地形里有没有生物群系；2：还有海洋、河流和沙滩（地形版本 14 起）；3：还有高山（15 起）
// 底稿的高度跟着变，原来的地方不够就换一块；实在没有内存就少留几份。返回 1 表示内存搬过家
int EXPORT(use_biomes)(int on) {
  biomes = on; HIGH = on > 2 ? TALLEST : 80; DEEP = HIGH - LOW;
  if (!drafts) return 0;
  for (int i = 0; i < side * side; i++) draftX[i] = 0x7FFFFFFF;
  int moved = cave_cache(side);
  while ((u32)side * side * 256 * DEEP > draftBytes) side--;
  return moved;
}
static float climate(int x, int z, float scale, u32 salt) {
  u32 s = ((u32)caveSeed ^ salt) * 2246822519u;
  return noise(x, z, scale, s) * 0.62f + noise(x + 77, z - 31, scale * 0.43f, s + 668265263u) * 0.26f + noise(x, z, scale * 0.13f, s + 1274126177u) * 0.12f;
}
static float heatAt(int x, int z) { return climate(x, z, 400, 0x7E17); }
static inline float ramp(float v) { return v <= 0 ? 0 : v >= 1 ? 1 : v * v * (3 - 2 * v); }
// 有多像沼泽，0 到 1：地势平坦、不冷不热的地方
static float swampy(int x, int z) {
  float flat = (climate(x, z, 330, 0x5A3) - 0.62f) * 14;
  if (flat <= 0) return 0;
  float heat = heatAt(x, z), a = (heat - 0.32f) * 16, b = (0.58f - heat) * 16;
  return ramp(flat < a ? flat < b ? flat : b : a < b ? a : b);
}
// 有多像海底、河底，0 到 1。出生点附近不会是大海
static float oceanic(int x, int z) {
  float dx = x - 64, dz = z - 64, far = (dx * dx + dz * dz) / 360000, c = climate(x, z, 700, 0x0CEA);
  if (far < 1) c += (1 - far) * 0.25f;
  return ramp((0.435f - c) * 22);
}
static float rivery(int x, int z) {
  float r = climate(x, z, 360, 0x21FE) - 0.5f;
  return ramp((0.021f - (r < 0 ? -r : r)) * 70);
}
// 有多像高山，0 到 1：沼泽和河的两边不隆起来
static float hilly(int x, int z) {
  float up = ramp((climate(x, z, 520, 0x3E11) - 0.615f) * 13);
  if (up <= 0) return 0;
  float r = climate(x, z, 360, 0x21FE) - 0.5f;
  return up * (1 - swampy(x, z)) * (1 - ramp((0.06f - (r < 0 ? -r : r)) * 25));
}
int EXPORT(biome_at)(int x, int z) {
  if (!biomes) return PLAINS;
  if (biomes > 1) {
    float sea = oceanic(x, z);
    if (sea > 0.5f) return OCEAN;
    if (sea > 0.2f) return BEACH;
    if (rivery(x, z) > 0.62f) return heatAt(x, z) < 0.305f ? FROZEN_RIVER : RIVER;
  }
  static const u8 TABLE[5][5] = {
    { SNOWY_PLAINS, SNOWY_PLAINS, SNOWY_PLAINS, SNOWY_TAIGA, SNOWY_TAIGA }, { PLAINS, PLAINS, FOREST, TAIGA, TAIGA },
    { PLAINS, PLAINS, FOREST, BIRCH_FOREST, FOREST }, { SAVANNA, SAVANNA, FOREST, FOREST, FOREST }, { DESERT, DESERT, DESERT, DESERT, DESERT } };
  if (swampy(x, z) > 0.5f) return SWAMP;
  if (biomes > 2 && hilly(x, z) > 0.45f) return HILLS;
  float heat = heatAt(x, z), damp = climate(x, z, 300, 0x3D9B);
  return TABLE[heat < 0.305f ? 0 : heat < 0.42f ? 1 : heat < 0.56f ? 2 : heat < 0.68f ? 3 : 4][damp < 0.35f ? 0 : damp < 0.46f ? 1 : damp < 0.54f ? 2 : damp < 0.64f ? 3 : 4];
}
// 地表高度，和地形版本 5 完全一样；沼泽压平到水面上下
static int surfaceTop(int x, int z) {
  u32 s = (u32)caveSeed * 2246822519u;
  float h = noise(x, z, 13.0f, s + 2246822519u) * 5.0f;
  h = noise(x, z, 34.0f, s) * 14.0f + h;
  h = noise(x, z, 6.0f, s + 198677742u) * 1.5f + h;
  if (biomes) { float wet = swampy(x, z); if (wet > 0) h += (5.2f + noise(x, z, 9.0f, s + 77u) * 4.2f - h) * wet; }
  if (biomes > 2) {
    float up = hilly(x, z);
    if (up > 0) { h += up * (8 + noise(x, z, 47.0f, s + 151u) * 38 + noise(x, z, 16.0f, s + 163u) * 11); if (h > 70) h = 70; }
  }
  if (biomes > 1) {
    float sea = oceanic(x, z), flow = sea < 1 ? rivery(x, z) : 0;
    if (flow > 0) { float bed = 1.2f + noise(x, z, 11.0f, s + 91u) * 2.4f; if (h > bed) h += (bed - h) * flow; }
    if (sea > 0) { float bed = noise(x, z, 31.0f, s + 113u) * 9 + noise(x, z, 12.0f, s + 127u) * 3; h += (bed - 11 - h) * sea; return toInt(h + 20) + 35; }
  }
  return toInt(h) + 55;
}
int EXPORT(surface_at)(int x, int z) { return surfaceTop(x, z); }
// ---- 噪声洞穴：芝士、意面、面条和柱子。大于 0 是石头 ----
static real rare2(real v) { return v < -0.75 ? 0.5 : v < -0.5 ? 0.75 : v < 0.5 ? 1 : v < 0.75 ? 2 : 3; }
static real rare3(real v) { return v < -0.5 ? 0.75 : v < 0 ? 1 : v < 0.5 ? 1.5 : 2; }
static real warped(int kind, real r, real x, real y, real z) { return r * dabs(noise3(kind, x / r, y / r, z / r)); }
static real hollow(real x, real y, real z, real depth) {   // depth：离地表多少格
  real rough = mapped(ROUGH_MOD, x, y, z, 0, -0.1) * (dabs(noise3(ROUGH, x, y, z)) - 0.4), slope = depth * 0.17;
  // 入口：能通到地表的意面洞
  real r3 = rare3(noise3(SPA3_RARE, x * 2, y, z * 2)), wide = mapped(SPA3_THICK, x, y, z, -0.065, -0.088);
  real spa3 = clampd(dmax(warped(SPA3A, r3, x, y, z), warped(SPA3B, r3, x, y, z)) + wide, -1, 1);
  real entrance = dmin(noise3(ENTRANCE, x * 0.75, y * 0.5, z * 0.75) + 0.37 + grade(y, -10, 30, 0.3, 0), rough + spa3), v;
  if (slope < 1.5625) v = 5 * entrance;   // 靠近地表只有入口
  else {
    real thick = mapped(SPA2_THICK, x * 2, y, z * 2, -0.6, -1.3), r2 = rare2(noise3(SPA2_MOD, x * 2, y, z * 2));
    real floor = dabs(mapped(SPA2_LIFT, x, 0, z, -8, 8) + grade(y, -64, 320, 8, -40)) + thick;
    real spa2 = clampd(dmax(warped(SPA2, r2, x, y, z) + 0.083 * thick, floor * floor * floor), -1, 1);
    real layer = noise3(CAVE_LAYER, x, y * 8, z), cheese = clampd(0.27 + noise3(CHEESE, x, y * 0.6666666666666666, z), -1, 1) + clampd(1.5 - 0.64 * slope, 0, 0.5);
    v = dmin(dmin(4 * layer * layer + cheese, entrance), spa2 + rough);
    real fat = mapped(PILLAR_THICK, x, y, z, 0, 1.1), pillar = (2 * noise3(PILLAR, x * 25, y * 0.3, z * 25) + mapped(PILLAR_RARE, x, y, z, 0, -2)) * fat * fat * fat;
    if (pillar >= 0.03) v = dmax(v, pillar);
  }
  return mixd(grade(y, -64, -40, 0, 1), 0.1171875, v);   // 靠近底部逐渐变实
}
// ---- 含水层：每 16x12x16 格一个中心，各有自己的水面；水面不同的地方隔着石头 ----
enum { DRY = -32512 };
static inline int deepLava(int y) { return y < -54; }
static struct Pool *poolAt(int gx, int gy, int gz) {
  struct Pool *p = &pools[blend(gx, gy, gz, 5) & 4095];
  if (p->ok && p->gx == gx && p->gy == gy && p->gz == gz) return p;
  struct Dice d = { blend(gx, gy, gz, (u32)caveSeed ^ 0x99) };
  p->ok = 1; p->gx = gx; p->gy = gy; p->gz = gz;
  p->x = gx * 16 + pick(&d, 10); p->y = gy * 12 + pick(&d, 9); p->z = gz * 16 + pick(&d, 10);
  int x = p->x, y = p->y, z = p->z, least = 0x7FFFFFFF, sunk = 0;
  p->level = deepLava(y) ? -54 : SURF_SEA + 1; p->lava = deepLava(y);
  static const signed char NEAR[13][2] = { { 0, 0 }, { -2, -1 }, { -1, -1 }, { 0, -1 }, { 1, -1 }, { -3, 0 }, { -2, 0 }, { -1, 0 }, { 1, 0 }, { -2, 1 }, { -1, 1 }, { 0, 1 }, { 1, 1 } };
  for (int i = 0; i < 13; i++) {
    int ground = surfaceTop(x + NEAR[i][0] * 16, z + NEAR[i][1] * 16) - 8, k = ground + 8;   // 原版的预估地表比真的地表低一些
    if (!i && y - 12 > k) return p;
    int above = y + 12 > k;
    if ((above || !i) && k < SURF_SEA + 1) {   // 这里是海
      if (!i) sunk = 1;
      if (above) return p;
    }
    if (ground < least) least = ground;
  }
  if (p->lava) return p;
  real near = sunk ? grade(least + 8 - y, 0, 64, 1, 0) : 0, flood = clampd(noise3(AQ_FLOOD, x, y * 0.67, z), -1, 1);
  if (flood - mixd(near, 0.8, -0.3) > 0) return p;   // 全满：和海面一样高
  if (flood - mixd(near, 0.4, -0.8) <= 0) { p->level = DRY; return p; }
  int band = floorDiv(y, 40), offset = (int)dfloor(noise3(AQ_SPREAD, floorDiv(x, 16), band * 0.7142857142857143, floorDiv(z, 16)) * 10 / 3) * 3;
  p->level = band * 40 + 20 + offset;
  if (p->level > least) p->level = least;
  if (p->level <= -10 && dabs(noise3(AQ_LAVA, floorDiv(x, 64), band, floorDiv(z, 64))) > 0.3) p->lava = 1;
  return p;
}
static inline int fillAt(const struct Pool *p, int y) { return deepLava(y) ? LAVA : y < p->level ? (p->lava ? LAVA : WATER) : 0; }
static real pressure(const struct Pool *a, const struct Pool *b, int x, int y, int z, real *wall) {
  int fa = fillAt(a, y), fb = fillAt(b, y);
  if (fa && fb && fa != fb) return 2;
  int gap = a->level > b->level ? a->level - b->level : b->level - a->level;
  if (!gap) return 0;
  real mid = 0.5 * (a->level + b->level), off = y + 0.5 - mid, t = gap / 2.0 - dabs(off), v;
  if (off > 0) v = t > 0 ? t / 1.5 : t / 2.5; else { t += 3; v = t > 0 ? t / 3 : t / 10; }
  if (v >= -2 && v <= 2) { if (*wall > 1e8) *wall = noise3(AQ_WALL, x, y * 0.5, z); return 2 * (*wall + v); }
  return 2 * v;
}
// 挖开的一格里是什么：空气、水、熔岩，或者还是石头（-1）。density 是负的，越负越空
static int substance(int x, int y, int z, real density) {
  if (deepLava(y)) return LAVA;
  int gx = floorDiv(x - 5, 16), gy = floorDiv(y + 1, 12), gz = floorDiv(z - 5, 16), d[3] = { 1 << 30, 1 << 30, 1 << 30 };
  struct Pool p[3];
  for (int a = 0; a < 2; a++) for (int b = -1; b < 2; b++) for (int c = 0; c < 2; c++) {
    const struct Pool *q = poolAt(gx + a, gy + b, gz + c);
    int dx = q->x - x, dy = q->y - y, dz = q->z - z, far = dx * dx + dy * dy + dz * dz;
    if (far <= d[0]) { d[2] = d[1]; p[2] = p[1]; d[1] = d[0]; p[1] = p[0]; d[0] = far; p[0] = *q; }
    else if (far <= d[1]) { d[2] = d[1]; p[2] = p[1]; d[1] = far; p[1] = *q; }
    else if (far <= d[2]) { d[2] = far; p[2] = *q; }
  }
  int fill = fillAt(&p[0], y);
  real s12 = 1 - (d[1] - d[0]) / 25.0, wall = 1e9;
  if (s12 <= 0 || (fill == WATER && deepLava(y - 1))) return fill;
  if (density + s12 * pressure(&p[0], &p[1], x, y, z, &wall) > 0) return -1;
  real s13 = 1 - (d[2] - d[0]) / 25.0, s23 = 1 - (d[2] - d[1]) / 25.0;
  if (s13 > 0 && density + s12 * s13 * pressure(&p[0], &p[2], x, y, z, &wall) > 0) return -1;
  if (s23 > 0 && density + s12 * s23 * pressure(&p[1], &p[2], x, y, z, &wall) > 0) return -1;
  return fill;
}
// ---- 雕刻的洞穴和峡谷：从 8 个区块以内出发，挖到这个区块里的部分 ----
static u8 *draft;
static int draftCx, draftCz;
static float girth[TALL];   // 峡谷每一层的宽窄
static inline float sine(float a) { return wave(a / 3.14159265f); }
static inline float cosine(float a) { return wave(a / 3.14159265f + 0.5f); }
static void scoop(real x, real y, real z, real across, real tall, real flat, int canyon) {
  int X = draftCx * 16, Z = draftCz * 16;
  if (dabs(x - X - 8) > 16 + across * 2 || dabs(z - Z - 8) > 16 + across * 2) return;
  int x0 = floorInt(x - across) - X - 1, x1 = floorInt(x + across) - X, z0 = floorInt(z - across) - Z - 1, z1 = floorInt(z + across) - Z;
  int y0 = floorInt(y - tall) - 1, y1 = floorInt(y + tall) + 1;
  if (x0 < 0) x0 = 0;
  if (z0 < 0) z0 = 0;
  if (x1 > 15) x1 = 15;
  if (z1 > 15) z1 = 15;
  if (y0 < LOW + 1) y0 = LOW + 1;
  if (y1 > HIGH - 1) y1 = HIGH - 1;
  for (int a = x0; a <= x1; a++) for (int c = z0; c <= z1; c++) {
    real dx = (X + a + 0.5 - x) / across, dz = (Z + c + 0.5 - z) / across, ring = dx * dx + dz * dz;
    if (ring >= 1) continue;
    for (int j = y1; j > y0; j--) {
      real dy = (j - 0.5 - y) / tall;
      if (canyon ? ring * girth[j - LOW - 1] + dy * dy / 6 >= 1 : dy <= flat || ring + dy * dy >= 1) continue;
      u8 *cell = &draft[(j - LOW) * 256 + c * 16 + a];
      if (*cell < 1 || *cell > 3) continue;   // 只挖石头、泥土和草方块
      int in = j <= -56 ? LAVA : substance(X + a, j, Z + c, 0);
      if (in >= 0) *cell = in;
    }
  }
}
static int tooFar(real x, real z, int step, int steps, float size) {
  real dx = x - draftCx * 16 - 8, dz = z - draftCz * 16 - 8, left = steps - step, r = size + 18;
  return dx * dx + dz * dz - left * left > r * r;
}
static void tunnel(u32 seed, real x, real y, real z, real wideK, real tallK, float size, float yaw, float pitch, int step, int steps, real flat) {
  struct Dice d = { seed };
  int fork = pick(&d, steps / 2) + steps / 4, steep = pick(&d, 6) == 0;
  float turn = 0, tip = 0;
  for (; step < steps; step++) {
    real wide = 1.5 + wave((float)step / (float)steps) * size;
    float c = cosine(pitch);
    x += cosine(yaw) * c; y += sine(pitch); z += sine(yaw) * c;
    pitch = pitch * (steep ? 0.92f : 0.7f) + tip * 0.1f; yaw += turn * 0.1f;
    tip *= 0.9f; turn *= 0.75f;
    float a = chance(&d), b = chance(&d), e = chance(&d); tip += (a - b) * e * 2;
    a = chance(&d); b = chance(&d); e = chance(&d); turn += (a - b) * e * 4;
    if (step == fork && size > 1) {
      u32 s1 = roll(&d), s2 = roll(&d); float t1 = chance(&d) * 0.5f + 0.5f, t2 = chance(&d) * 0.5f + 0.5f;
      tunnel(s1, x, y, z, wideK, tallK, t1, yaw - 1.5707964f, pitch / 3, step, steps, flat);
      tunnel(s2, x, y, z, wideK, tallK, t2, yaw + 1.5707964f, pitch / 3, step, steps, flat);
      return;
    }
    if (pick(&d, 4) == 0) continue;
    if (tooFar(x, z, step, steps, size)) return;
    scoop(x, y, z, wide * wideK, wide * tallK, flat, 0);
  }
}
static void carveFrom(int cx, int cz) {
  static const struct { float odds; int low, high; } KINDS[2] = { { 0.15f, -56, 180 }, { 0.07f, -56, 47 } };
  for (int k = 0; k < 2; k++) {
    struct Dice d = { blend(cx, cz, k, (u32)caveSeed ^ 0x111) };
    if (chance(&d) > KINDS[k].odds) continue;
    for (int n = pick(&d, pick(&d, pick(&d, 15) + 1) + 1); n > 0; n--) {
      real x = cx * 16 + pick(&d, 16), z = cz * 16 + pick(&d, 16), y = KINDS[k].low + pick(&d, KINDS[k].high - KINDS[k].low + 1);
      real wideK = 0.7 + chance(&d) * 0.7, tallK = 0.8 + chance(&d) * 0.5, flat = -1 + chance(&d) * 0.6;
      int trunks = 1;
      if (pick(&d, 4) == 0) {   // 四分之一有一个圆形的大厅
        real squash = 0.1 + chance(&d) * 0.8, r = 2.5 + chance(&d) * 6;
        scoop(x + 1, y, z, r, r * squash, flat, 0);
        trunks += pick(&d, 4);
      }
      while (trunks--) {
        float yaw = chance(&d) * 6.2831855f, pitch = (chance(&d) - 0.5f) / 4, size = chance(&d) * 2;
        size += chance(&d);
        if (pick(&d, 10) == 0) { float a = chance(&d); size *= a * chance(&d) * 3 + 1; }
        int steps = 112 - pick(&d, 28);
        tunnel(roll(&d), x, y, z, wideK, tallK, size, yaw, pitch, 0, steps, flat);
      }
    }
  }
  struct Dice d = { blend(cx, cz, 9, (u32)caveSeed ^ 0x222) };
  if (chance(&d) > 0.01f) return;
  real x = cx * 16 + pick(&d, 16), z = cz * 16 + pick(&d, 16), y = 10 + pick(&d, 58);
  float yaw = chance(&d) * 6.2831855f, pitch = (chance(&d) - 0.5f) / 4, size = chance(&d) * 4; size += chance(&d) * 2;
  int steps = (int)(112 * (0.75f + chance(&d) * 0.25f));
  float turn = 0, tip = 0, f = 1;
  d.n = roll(&d);
  for (int i = 0; i < TALL; i++) { if (!i || pick(&d, 3) == 0) { float a = chance(&d); f = 1 + a * chance(&d); } girth[i] = f * f; }
  for (int step = 0; step < steps; step++) {
    real wide = 1.5 + wave((float)step / (float)steps) * size, tall = wide * 3;
    wide *= 0.75 + chance(&d) * 0.25; tall *= 0.75 + chance(&d) * 0.25;
    float c = cosine(pitch);
    x += cosine(yaw) * c; y += sine(pitch); z += sine(yaw) * c;
    pitch = pitch * 0.7f + tip * 0.05f; yaw += turn * 0.05f;
    tip *= 0.8f; turn *= 0.5f;
    float a = chance(&d), b = chance(&d), e = chance(&d); tip += (a - b) * e * 2;
    a = chance(&d); b = chance(&d); e = chance(&d); turn += (a - b) * e * 4;
    if (pick(&d, 4) == 0) continue;
    if (tooFar(x, z, step, steps, size)) return;
    scoop(x, y, z, wide, tall, 0, 1);
  }
}
// 做一个区块的底稿：石头 -> 噪声洞穴 -> 雕刻的洞穴 -> 草皮泥土 -> 基岩
static const u8 *draftOf(int cx, int cz) {
  int i = modulo(cz, side) * side + modulo(cx, side);
  draft = drafts + (u32)i * 256 * DEEP;
  if (draftX[i] == cx && draftZ[i] == cz) return draft;
  draftX[i] = cx; draftZ[i] = cz; draftCx = cx; draftCz = cz;
  enum { MOST = (TALLEST - LOW) / 8 + 1 };
  const int ROWS = DEEP / 8 + 1;
  static real grid[5][MOST][5], thin[4][5][MOST][5];   // 每 4x8x4 格算一次，中间插值（和原版一样）
  static short tops[256];
  for (int k = 0; k < 256; k++) tops[k] = surfaceTop(cx * 16 + (k & 15), cz * 16 + (k >> 4));
  for (int a = 0; a < 5; a++) for (int c = 0; c < 5; c++) {
    int x = cx * 16 + a * 4, z = cz * 16 + c * 4, top = surfaceTop(x, z);
    for (int j = 0; j < ROWS; j++) {
      int y = LOW + j * 8;
      if (y > top + 16) { grid[a][j][c] = 1; thin[0][a][j][c] = -1; continue; }
      grid[a][j][c] = hollow(x, y, z, top + 0.5 - y);
      real on = y < -60 ? -1 : noise3(NOODLE, x, y, z);
      thin[0][a][j][c] = on;
      thin[1][a][j][c] = mapped(NOODLE_THICK, x, y, z, -0.05, -0.1);
      thin[2][a][j][c] = noise3(RIDGE_A, x * 2.6666666666666665, y * 2.6666666666666665, z * 2.6666666666666665);
      thin[3][a][j][c] = noise3(RIDGE_B, x * 2.6666666666666665, y * 2.6666666666666665, z * 2.6666666666666665);
    }
  }
  __builtin_memset(draft, 0, 256 * DEEP);
  for (int a = 0; a < 4; a++) for (int c = 0; c < 4; c++) for (int j = 0; j < ROWS - 1; j++) {
    real k[8], n[4][8];
    int noodles = 0, open = 0;
    for (int q = 0; q < 8; q++) {
      int qa = a + (q & 1), qj = j + (q >> 1 & 1), qc = c + (q >> 2);
      k[q] = grid[qa][qj][qc]; open |= k[q] <= 0;
      for (int m = 0; m < 4; m++) n[m][q] = thin[m][qa][qj][qc];
      noodles |= n[0][q] >= 0;
    }
#define LERP(v) mixd(tz, mixd(ty, mixd(tx, v[0], v[1]), mixd(tx, v[2], v[3])), mixd(ty, mixd(tx, v[4], v[5]), mixd(tx, v[6], v[7])))
    for (int dy = 0; dy < 8; dy++) for (int dz = 0; dz < 4; dz++) for (int dx = 0; dx < 4; dx++) {
      int column = (c * 4 + dz) * 16 + a * 4 + dx, y = LOW + j * 8 + dy;
      if (y > tops[column]) continue;
      u8 *cell = &draft[(y - LOW) * 256 + column];
      *cell = 2;
      if (!open && !noodles) continue;
      real tx = dx / 4.0, ty = dy / 8.0, tz = dz / 4.0, v = clampd(LERP(k) * 0.64, -1, 1);
      v = v / 2 - v * v * v / 24;
      if (noodles && y >= -60 && LERP(n[0]) >= 0) v = dmin(v, LERP(n[1]) + 1.5 * dmax(dabs(LERP(n[2])), dabs(LERP(n[3]))));
      if (v > 0) continue;
      int in = substance(cx * 16 + (column & 15), y, cz * 16 + (column >> 4), v);
      if (in >= 0) *cell = in;
    }
#undef LERP
  }
  for (int b = -8; b <= 8; b++) for (int a = -8; a <= 8; a++) carveFrom(cx + a, cz + b);
  u32 s = (u32)caveSeed * 2246822519u;
  for (int k = 0; k < 256; k++) {
    int x = cx * 16 + (k & 15), z = cz * 16 + (k >> 4), top = tops[k], soil = biomes || noise(x, z, 11.0f, s + 2445500261u) <= 0.74f, thick = 0;
    for (int y = top + 1; y <= SURF_SEA; y++) draft[(y - LOW) * 256 + k] = WATER;
    // 露出来的地面：离地表 8 格以内才有草皮，下面 3 层泥土；水下是泥土
    int land = biomes ? biome_at(x, z) : PLAINS, dry = land == DESERT || land == BEACH, floor = land == OCEAN || (land == BEACH && top < SURF_SEA - 5);   // 沙漠：3 到 4 格沙子（悬空的地方是砂岩），下面几格砂岩
    if (land == HILLS && noise(x, z, 13.0f, s + 211u) * 0.7f + noise(x, z, 5.0f, s + 223u) * 0.3f > 0.64f) soil = 0;   // 高山上东一片西一片露着石头
    if (floor) for (int y = top, n = 0; n < 4 && y >= top - 8; y--) {   // 海底：3、4 格沙砾，悬空的地方留着石头
      u8 *cell = &draft[(y - LOW) * 256 + k];
      if (*cell != 2) { n = 0; continue; }
      if (cell[-256] && !fluid(cell[-256])) *cell = GRAVEL;
      n++;
    }
    else if (dry) for (int y = top, n = 0, most = 4 + (int)(noise(x, z, 7.0f, s + 99u) * 6); y >= top - 24; y--) {
      u8 *cell = &draft[(y - LOW) * 256 + k];
      if (*cell != 2) { n = 0; continue; }
      if (!n && y < top - 8) break;
      if (n < 4) *cell = cell[-256] && !fluid(cell[-256]) ? SAND : SANDSTONE; else if (n < 4 + most) *cell = SANDSTONE;
      n++;
    }
    for (int y = top; soil && !dry && !floor && y >= top - 11; y--) {
      u8 *cell = &draft[(y - LOW) * 256 + k];
      if (*cell != 2) { thick = 0; continue; }
      if (!thick) { if (y < top - 8) break; *cell = cell[256] ? 3 : 1; thick = 1; }
      else if (thick < 4) { *cell = 3; thick++; }
    }
    for (int y = 0; y < 5; y++) if (!y || root(x, y, z, s)) draft[y * 256 + k] = BEDROCK;
  }
  return draft;
}
// 把 (cx, cz) 周围 5x5 个区块的底稿拼进草稿（80x80 格，-64 到 95 层）。最外一圈只要地表附近的
void EXPORT(caverns)(int cx, int cz) {
  const int SPAN = HIGH > 80 ? 208 : 160;
  enum { N = 80, SKIN = 48 - LOW };
  __builtin_memset(area, 2, N * N * SKIN);
  __builtin_memset(area + N * N * DEEP, 0, N * N * (SPAN - DEEP));
  for (int c = 0; c < 5; c++) for (int a = 0; a < 5; a++) {
    const u8 *from = draftOf(cx + a - 2, cz + c - 2);
    for (int y = a == 0 || c == 0 || a == 4 || c == 4 ? SKIN : 0; y < DEEP; y++) for (int k = 0; k < 16; k++)
      __builtin_memcpy(area + (y * N + c * 16 + k) * N + a * 16, from + y * 256 + k * 16, 16);
  }
  // 水和熔岩旁边、下面空着的地方用石头堵上，免得悬着一面水墙
  static const int SIDE[5] = { 1, -1, N, -N, N * N };
  for (int y = 1, most = HIGH > 80 ? DEEP - 2 : SURF_SEA - LOW; y <= most; y++) for (int k = 15; k < N - 15; k++) for (int x = 15; x < N - 15; x++) {
    u8 *p = &area[(y * N + k) * N + x];
    if (*p) continue;
    for (int n = 0; n < 5; n++) if (fluid(p[SIDE[n]])) { *p = 2; break; }
  }
}

// 矿脉（原版 OreFeature）：沿一条斜线放一串球，只替换石头。数量、大小和高度按原版 1.18 起的主世界；tries 以十分之一次计，peak = 1 是三角分布
// hide：贴着空气的矿石有百分之几不生成（只在有洞穴的地形里）
static const struct { int block, size, tries, low, high, peak, hide; } VEINS[] = {
  { 3, 33, 70, 0, 160, 0 }, { 10, 33, 140, -64, 320, 0 }, { 11, 17, 200, 0, 192, 1, 50 }, { 12, 9, 100, -24, 56, 1 }, { 12, 4, 100, -64, 72, 0 },
  { 13, 9, 40, -64, 32, 1, 50 }, { 13, 9, 5, -64, -48, 0, 50 },
  { DIAMOND_ORE, 4, 70, -144, 16, 1, 50 }, { DIAMOND_ORE, 8, 20, -64, -4, 0, 50 }, { DIAMOND_ORE, 12, 1, -144, 16, 1, 70 }, { DIAMOND_ORE, 8, 40, -144, 16, 1, 100 },
  { RED_ORE, 8, 40, -64, 15, 0, 0 }, { RED_ORE, 8, 80, -96, -32, 1, 0 },
  { LAPIS_ORE, 7, 20, -32, 32, 1, 0 }, { LAPIS_ORE, 7, 40, -64, 64, 0, 100 },
  { 12, 9, 900, 80, 384, 1 } };   // 钻石从地形版本 7（caves = 2）起有，红石从 8（caves = 3）起有，青金石从 11（caves = 4）起有
// 区块 (cx, cz) 的矿脉写进草稿。草稿的最小角是 (x0, low, z0)，n x n 格，到 high - 1 层；top 以上没有石头，不用试
// ==== 下界（原版 noise_settings/nether.json 和下界荒地的地表规则）====
static struct Octave base[40], extraN[3][18];   // base：0-7 主噪声，8-23 下限，24-39 上限（都是频率从高到低）
static struct { int n; } extraSpan[3];
static int netherOk, netherSeed;
static void shuffle(struct Octave *o, u32 a, u32 b) {
  struct Dice d = { blend((u32)netherSeed, a, b, 0x4E) };
  o->x = chance(&d) * 256.0; o->y = chance(&d) * 256.0; o->z = chance(&d) * 256.0;
  for (int j = 0; j < 256; j++) o->perm[j] = j;
  for (int j = 0; j < 256; j++) { int s = j + pick(&d, 256 - j); u8 t = o->perm[j]; o->perm[j] = o->perm[s]; o->perm[s] = t; }
}
static void netherStart(int seed) {
  static const struct { int first, n; float amp[9]; } LIST[3] = { { -8, 9, { 1, 1, 1, 1, 0, 0, 0, 0, 0.013333333f } }, { -8, 9, { 1, 1, 1, 1, 0, 0, 0, 0, 0.013333333f } }, { -6, 3, { 1, 1, 1 } } };   // 灵魂沙、沙砾、地表厚度
  if (netherOk && netherSeed == seed) return;
  netherOk = 1; netherSeed = seed;
  for (int i = 0; i < 40; i++) shuffle(&base[i], 1, i);
  for (int k = 0; k < 3; k++) {
    int last = LIST[k].n - 1, m = 0;
    real scale = 1.0 / 6 / (0.1 * (1 + 1.0 / (last + 1)));
    for (int half = 0; half < 2; half++) for (int i = 0; i <= last; i++) {
      if (LIST[k].amp[i] == 0) continue;
      struct Octave *o = &extraN[k][m++];
      shuffle(o, 2 + k, half * 16 + i);
      real f = 1;
      for (int e = LIST[k].first + i; e < 0; e++) f /= 2;
      o->freq = half ? f * 1.0181268882175227 : f;
      o->amp = scale * LIST[k].amp[i] * (real)(1 << last) / (real)((1 << (last + 1)) - 1) / (real)(1 << i);
    }
    extraSpan[k].n = m;
  }
}
static real extraNoise(int k, real x, real z) { real sum = 0; for (int i = 0; i < extraSpan[k].n; i++) { const struct Octave *o = &extraN[k][i]; sum += o->amp * perlin(o, x * o->freq, 0, z * o->freq); } return sum; }
// 老式的柏林噪声：y 方向按 step 分层，看起来有一级级的台阶
static real smeared(const struct Octave *o, real x, real y, real z, real step, real most) {
  x += o->x; y += o->y; z += o->z;
  real fx = dfloor(x), fy = dfloor(y), fz = dfloor(z);
  int X = (int)((long long)fx & 255), Y = (int)((long long)fy & 255), Z = (int)((long long)fz & 255);
  x -= fx; y -= fy; z -= fz;
  real t = most >= 0 && most < y ? most : y, g = y - dfloor(t / step + 1e-7) * step;
  const u8 *p = o->perm;
#define P(i) p[(i) & 255]
  int a = P(X) + Y, b = P(X + 1) + Y, aa = P(a) + Z, ab = P(a + 1) + Z, ba = P(b) + Z, bb = P(b + 1) + Z;
  real u = ease(x), v = ease(y), w = ease(z);
  return mixd(w, mixd(v, mixd(u, slopeOf(P(aa), x, g, z), slopeOf(P(ba), x - 1, g, z)), mixd(u, slopeOf(P(ab), x, g - 1, z), slopeOf(P(bb), x - 1, g - 1, z))),
    mixd(v, mixd(u, slopeOf(P(aa + 1), x, g, z - 1), slopeOf(P(ba + 1), x - 1, g, z - 1)), mixd(u, slopeOf(P(ab + 1), x, g - 1, z - 1), slopeOf(P(bb + 1), x - 1, g - 1, z - 1))));
#undef P
}
static real blended(real x, real y, real z) {   // xz_scale 0.25，y_scale 0.375，xz_factor 80，y_factor 60，smear 8
  real dx = x * 684.412 * 0.25, dy = y * 684.412 * 0.375, dz = z * 684.412 * 0.25, sx = dx / 80, sy = dy / 60, sz = dz / 80, step = 684.412 * 0.375 * 8, small = step / 60, n = 0, o = 1;
  for (int i = 0; i < 8; i++, o /= 2) n += smeared(&base[i], sx * o, sy * o, sz * o, small * o, sy * o) / o;
  real q = (n / 10 + 1) / 2, lo = 0, hi = 0;
  o = 1;
  for (int i = 0; i < 16; i++, o /= 2) {
    if (q < 1) lo += smeared(&base[8 + i], dx * o, dy * o, dz * o, step * o, dy * o) / o;
    if (q > 0) hi += smeared(&base[24 + i], dx * o, dy * o, dz * o, step * o, dy * o) / o;
  }
  return (q <= 0 ? lo : q >= 1 ? hi : lo + (hi - lo) * q) / 512 / 128;
}
// 在 area 里生成 n x n 列、0-127 层的下界：下界岩、31 层以下的熔岩海、岸边的灵魂沙和沙砾、上下的基岩
void EXPORT(nether)(int seed, int x0, int z0, int n) {
  static float *cells[33][33];
  static struct Column { int x, z, ok; float v[17]; } columns[128 * 128];   // 每 4 格算一列，相邻的区块共用
  int m = n / 4 + 1;
  if (!netherOk || netherSeed != seed) for (int i = 0; i < 128 * 128; i++) columns[i].ok = 0;
  netherStart(seed);
  for (int i = 0; i < m; i++) for (int k = 0; k < m; k++) {
    int cx = (x0 >> 2) + i, cz = (z0 >> 2) + k;
    struct Column *c = &columns[(cz & 127) << 7 | (cx & 127)];
    cells[i][k] = c->v;
    if (c->ok && c->x == cx && c->z == cz) continue;
    c->x = cx; c->z = cz; c->ok = 1;
    for (int j = 0; j <= 16; j++) {
      real y = j * 8, d = blended(cx * 4, y, cz * 4);
      d = mixd(grade(y, 104, 128, 1, 0), 0.9375, d);
      c->v[j] = mixd(grade(y, -8, 24, 0, 1), 2.5, d);
    }
  }
  for (int z = 0; z < n; z++) for (int x = 0; x < n; x++) {
    int i = x >> 2, k = z >> 2; real u = (x & 3) / 4.0, w = (z & 3) / 4.0, col[17];
    for (int j = 0; j <= 16; j++) col[j] = mixd(w, mixd(u, cells[i][k][j], cells[i + 1][k][j]), mixd(u, cells[i][k + 1][j], cells[i + 1][k + 1][j]));
    int wx = x0 + x, wz = z0 + z, deep = 0;
    int known = 0, thick = 0, soul = 0, stony = 0;
    for (int y = 127; y >= 0; y--) {
      u8 *c = &area[(y * n + z) * n + x];
      int solidHere = mixd((y & 7) / 8.0, col[y >> 3], col[(y >> 3) + 1]) > 0;
      if (y == 0 || y == 127 || (y < 5 && root(wx, y, wz, (u32)seed + 7)) || (y > 122 && root(wx, 127 - y, wz, (u32)seed + 9))) { *c = BEDROCK; deep++; continue; }
      if (!solidHere) { if (y < 32) *c = LAVA; else { *c = 0; deep = 0; } continue; }
      deep++; *c = NETHERRACK;
      if (y > 35 || y < 24 || deep > 12) continue;
      if (!known) {
        known = 1; soul = extraNoise(0, wx, wz) >= -0.012; stony = extraNoise(1, wx, wz) >= -0.012;
        thick = (int)dfloor(extraNoise(2, wx, wz) * 2.75 + 3 + hash((u32)wx * 374761393u + (u32)wz * 668265263u + (u32)seed) * 0.25);
      }
      if (soul && deep <= (thick > 0 ? thick : 0) + 1 && thick > 0 && y + deep >= 30 && y + deep < 36) *c = SOUL_SAND;
      if (deep == 1 && y >= 31 && y < 35 && stony && (y >= 32 || thick > 0) && *c != SOUL_SAND) *c = GRAVEL;
    }
  }
}
void EXPORT(veins)(int seed, int cx, int cz, int x0, int z0, int n, int low, int high, int top, int caves) {
  u32 own = (u32)cx * 0x4F9939F5u ^ (u32)cz * 0x1EF1565Bu ^ ((u32)seed ^ 0x66u) * 0x297A2D39u;
  own = (own ^ own >> 15) * 0x2C1B3C6Du; own ^= own >> 13;
  int layer = n * n;
  for (int v = 0; v < (int)(sizeof VEINS / sizeof *VEINS); v++) {
    if ((VEINS[v].block == DIAMOND_ORE && caves < 2) || (VEINS[v].block == RED_ORE && caves < 3) || (VEINS[v].block == LAPIS_ORE && caves < 4) || (v == 15 && caves < 5)) continue;   // 高山上的铁矿从 15 起有
    dice = own + v * 0x9E3779B9u;
    int size = VEINS[v].size, count = (int)((float)VEINS[v].tries / 10 + rnd()), span = VEINS[v].high - VEINS[v].low;
    for (int t = 0; t < count; t++) {
      dice = (own ^ (u32)(v * 1000 + t + 1) * 0x85EBCA6Bu) * 0xC2B2AE35u;   // 每一条自己一串随机数，跳过哪条都不影响别的
      float x = (float)(cx * 16 - x0) + rnd() * 16, z = (float)(cz * 16 - z0) + rnd() * 16;
      float y = (float)VEINS[v].low + (VEINS[v].peak ? (rnd() + rnd()) * 0.5f : rnd()) * (float)span, turn = rnd(), half = (float)size / 8;
      if (y - 6 > (float)top || y + 6 < (float)low) continue;
      float dx = wave(turn) * half, dz = wave(turn + 0.5f) * half, y0 = y + (float)(int)(rnd() * 3) - 2, y1 = y + (float)(int)(rnd() * 3) - 2;
      for (int i = 0; i < size; i++) {
        float f = (float)i / (float)size, px = x + dx * (1 - 2 * f), pz = z + dz * (1 - 2 * f), py = y0 + (y1 - y0) * f - (float)low;
        float r = ((wave(f) + 1) * rnd() * (float)size / 16 + 1) / 2;
        for (int j = floorInt(py - r); j <= floorInt(py + r); j++) for (int c = floorInt(pz - r); c <= floorInt(pz + r); c++) for (int a = floorInt(px - r); a <= floorInt(px + r); a++) {
          float ex = (float)a + 0.5f - px, ey = (float)j + 0.5f - py, ez = (float)c + 0.5f - pz;
          if (ex * ex + ey * ey + ez * ez >= r * r || a < 0 || c < 0 || a >= n || c >= n || j < 0 || j >= high - low) continue;
          u8 *p = &area[j * layer + c * n + a];
          if (*p != 2) continue;
          if (caves && VEINS[v].hide && a && c && j && a < n - 1 && c < n - 1 && blend(x0 + a, low + j, z0 + c, v) % 100 < (u32)VEINS[v].hide && (!p[1] || !p[-1] || !p[n] || !p[-n] || !p[layer] || !p[-layer])) continue;
          *p = VEINS[v].block;
        }
      }
    }
  }
}
// 从 n x n 的草稿里取出最小角在 (a, c) 的一个区块，放进 fresh 的 low 到 high - 1 层
void EXPORT(take)(int n, int a, int c, int low, int high) {
  for (int y = low; y < high; y++) for (int k = 0; k < 16; k++) __builtin_memcpy(fresh + (y - MINY) * 256 + k * 16, area + (y - low) * n * n + (c + k) * n + a, 16);
}

static u8 kinds[256], forms[256][6];   // 见“碰撞”
// 200-214 号方块由几个长方体拼成，各种状态的都先列好
struct Form { u8 n, box[9][6]; };
static struct Form bedForm[8], slabForm[2], gateForm[16], gateLook[8], paneForm[16], vineForm[32], stemForm[12], repeaterForm, stairForm[256], doorForm[24], leverForm[256], buttonForm[256], plateForm, wireForm[81], snowForm[8], snowBody[8], cactusForm, cactusBody, caneForm, wholeForm, portalForm[2], cakeForm[7], fenceForm[16], fenceBody[16], miscForm[5], trapForm[32], pistonForm[48];   // Body：碰撞用的，比看到的矮一点
static const struct Form *formOf(int b, int e) {
  return b == MISC ? e >= 96 ? &stemForm[(e & 15) % 12] : e >= 64 ? &vineForm[e & 31] : &miscForm[e == 48 ? 4 : e < 2 ? 0 : e == 2 ? 1 : (e & 7) > 1 ? 3 : 2] : b == BED ? &bedForm[e & 7] : b == SLABS ? &slabForm[e & 1] : b == REPEATER ? &repeaterForm : b == CAKE ? &cakeForm[e % 7] : b == SNOW ? &snowBody[e & 7] : b == CACTUS ? &cactusBody : b == CANE ? &caneForm : b == FENCE ? &fenceBody[e & 15] : stair(b) ? &stairForm[e] : b == IRON_DOOR ? e >= 128 ? &paneForm[e & 15] : e >= 112 ? &gateForm[e & 15] : e & 64 ? &pistonForm[e < 112 ? e - 64 : 0] : e & 32 ? &trapForm[e & 31] : &doorForm[e < 24 ? e : 0] : b == LEVER ? &leverForm[e] : b == BUTTON ? &buttonForm[e] : b < RED_TORCH ? &plateForm : b >= WIRE ? &wireForm[(((b - WIRE) << 8 | e) >> 4) % 81] : 0;
}
static const struct Form *lookForm(int b, int e) { return b == IRON_DOOR && e >= 112 && e < 128 ? &gateLook[e & 7] : b == SLABS || b == REPEATER || b == BED || b == MISC ? formOf(b, e) : b == CAKE ? &cakeForm[e % 7] : b == PORTAL ? &portalForm[e & 1] : b >= CUBES ? &wholeForm : b == SNOW ? &snowForm[e & 7] : b == CACTUS ? &cactusForm : b == FENCE ? &fenceForm[e & 15] : formOf(b, e); }   // 选中框
static inline int solidAt(int x, int y, int z);
static inline int extAt(int x, int y, int z) { int i = at(x, y, z); return i < 0 ? 0 : extOf(i); }
int EXPORT(form_of)(int id) { const struct Form *f = id < 512 ? 0 : lookForm(WIDE + ((id - 512) >> 8), id & 255); return (int)f; }
// 射线碰到几个长方体里最近的那个
static int hitForm(const struct Form *f, const double *o, const double *d, const int *c, double reach, int *normal) {
  double best = 1e9; int got = 0;
  for (int n = 0; n < f->n; n++) {
    double in = -1e9, out = 1e9; int axis = -1, miss = 0;
    for (int a = 0; a < 3; a++) {
      double lo = c[a] + f->box[n][a] / 16.0, hi = c[a] + f->box[n][a + 3] / 16.0;
      if (__builtin_fabs(d[a]) < 0.000001) { if (o[a] < lo || o[a] > hi) miss = 1; continue; }
      double t0 = (lo - o[a]) / d[a], t1 = (hi - o[a]) / d[a];
      if (t0 > t1) { double t = t0; t0 = t1; t1 = t; }
      if (t0 > in) { in = t0; axis = a; }
      if (t1 < out) out = t1;
    }
    if (miss || in > out || out < 0 || in > reach || axis < 0 || in >= best) continue;
    best = in; got = 1;
    for (int a = 0; a < 3; a++) normal[a] = a == axis ? (d[a] > 0 ? -1 : 1) : 0;
  }
  return got;
}
// ---- 射线检测 ----
// 花按所在的 x、z 随机偏开最多 1/4 格（原版的算法）。返回 0-255：低 4 位是 x，高 4 位是 z，每份 1/30 格，7.5 是正中
int EXPORT(plant_shift)(int x, int z) {
  long long l = (long long)(int)((u32)x * 3129871u) ^ (long long)z * 116129781ll;
  l = (long long)((unsigned long long)l * (unsigned long long)l * 42317861ull + (unsigned long long)l * 11ull) >> 16;
  return (int)(l & 15) | (int)(l >> 8 & 15) << 4;
}
// 矮草丛还会随机往下沉 0 到 1/5 格：返回 0-15
int EXPORT(plant_sink)(int x, int z) {
  long long l = (long long)(int)((u32)x * 3129871u) ^ (long long)z * 116129781ll;
  l = (long long)((unsigned long long)l * (unsigned long long)l * 42317861ull + (unsigned long long)l * 11ull) >> 16;
  return (int)(l >> 4 & 15);
}
// 选取框（像素）：小麦每长一个阶段高 2，耕地高 15，树苗 12x12x12，花 6x10x6，蘑菇 6x6x6，立着的告示牌 8x16x8，墙上的告示牌 16x8x2。射线打中时返回 1，并给出打中的是哪一面
static int hitThin(int b, const double *o, const double *d, const int *c, double reach, int *normal) {
  if (b == RED_TORCH || b == RED_TORCH + 1) b = TORCH + extAt(c[0], c[1], c[2]) % 5;
  else if (wide(b)) return hitForm(lookForm(b, extAt(c[0], c[1], c[2])), o, d, c, reach, normal);
  int s = b == DANDELION || b == POPPY ? plant_shift(c[0], c[2]) : -1;
  int bush = b == DEAD_BUSH || b == SHORT_GRASS;
  double half = b == SAPLING || bush ? 0.375 : 0.1875, tall = b == SAPLING ? 0.75 : bush ? 0.8125 : s >= 0 ? 0.625 : 0.375;
  double mid[3] = { s < 0 ? 0.5 : 0.25 + (double)(s & 15) / 30.0, 0, s < 0 ? 0.5 : 0.25 + (double)(s >> 4) / 30.0 };
  double box0[3], box1[3];
  for (int a = 0; a < 3; a++) {
    box0[a] = a == 1 ? 0.0 : mid[a] - half; box1[a] = a == 1 ? tall : mid[a] + half;
    if (halved(b)) { box0[a] = a == 1 && b == SLAB_TOP ? 0.5 : 0.0; box1[a] = a == 1 && b == SLAB ? 0.5 : 1.0; }
    if (farm(b)) { box0[a] = 0; box1[a] = a == 1 ? 0.9375 : 1; }
    if (crop(b)) { box0[a] = 0; box1[a] = a == 1 ? (b - CROP + 1) * 0.125 : 1; }
    if (sign(b)) { box0[a] = a == 1 ? 0.0 : 0.25; box1[a] = a == 1 ? 1.0 : 0.75; }
  }
  if (b == FIRE) for (int a = 0; a < 3; a++) { box0[a] = 0; box1[a] = a == 1 && solid(block(c[0], c[1] - 1, c[2])) ? 0.0625 : 1; }
  if (chest(b)) {   // 14x14x14，大箱子连着的那一边伸到头
    static const u8 RIGHT[4] = { 3, 2, 0, 1 };   // 朝北南西东时，顺时针那一边是东西北南
    int face = (b - CHEST) & 3, type = (b - CHEST) >> 2, side = type == 1 ? RIGHT[face] : type == 2 ? RIGHT[face] ^ 1 : -1;
    for (int a = 0; a < 3; a++) { box0[a] = a == 1 ? 0 : 0.0625; box1[a] = a == 1 ? 0.875 : 0.9375; }
    if (side == 0) box0[2] = 0; if (side == 1) box1[2] = 1; if (side == 2) box0[0] = 0; if (side == 3) box1[0] = 1;
  } else if (torch(b)) {   // 立着的 4x10x4；墙上的 5x10x5，贴着后面那块
    box0[0] = box0[2] = 0.375; box1[0] = box1[2] = 0.625; box0[1] = 0; box1[1] = 0.625;
    if (b > TORCH) {
      int k = b - TORCH - 1, a = k < 2 ? 2 : 0;
      box0[0] = box0[2] = 0.34375; box1[0] = box1[2] = 0.65625; box0[1] = 0.1875; box1[1] = 0.8125;
      if (k & 1) { box0[a] = 0; box1[a] = 0.3125; } else { box0[a] = 0.6875; box1[a] = 1; }
    }
  } else if (b >= WALL_SIGN && b < SIGN_END) {
    int k = b - WALL_SIGN, a = k < 2 ? 2 : 0, low = k & 1;   // 贴着后面那块：朝北在 z 大的一侧，朝南在 z 小的一侧
    box0[0] = box0[2] = 0; box1[0] = box1[2] = 1; box0[1] = 0.28125; box1[1] = 0.78125;
    if (low) box1[a] = 0.125; else box0[a] = 0.875;
  }
  if (panel(b) || rail(b)) for (int a = 0; a < 3; a++) { box0[a] = forms[b][a] / 16.0; box1[a] = forms[b][a + 3] / 16.0; }
  double in = -1e9, out = 1e9;
  int axis = -1;
  for (int a = 0; a < 3; a++) {
    double lo = (double)c[a] + box0[a], hi = (double)c[a] + box1[a];
    if (__builtin_fabs(d[a]) < 0.000001) { if (o[a] < lo || o[a] > hi) return 0; continue; }
    double t0 = (lo - o[a]) / d[a], t1 = (hi - o[a]) / d[a];
    if (t0 > t1) { double t = t0; t0 = t1; t1 = t; }
    if (t0 > in) { in = t0; axis = a; }
    if (t1 < out) out = t1;
  }
  if (in > out || out < 0 || in > reach || axis < 0) return 0;
  for (int a = 0; a < 3; a++) normal[a] = a == axis ? (d[a] > 0 ? -1 : 1) : 0;
  return 1;
}
void EXPORT(raycast)(double ox, double oy, double oz, double dx, double dy, double dz, double reach) {
  double o[3] = { ox, oy, oz }, d[3] = { dx, dy, dz }, step[3], next[3];
  int c[3], p[3], s[3];
  state[5] = 0;
  for (int a = 0; a < 3; a++) {
    c[a] = p[a] = floorInt(o[a]);
    s[a] = d[a] > 0.0 ? 1 : -1;
    double m = __builtin_fabs(d[a]);
    int moving = m > 0.000001;
    step[a] = moving ? 1.0 / m : 1000000000.0;
    next[a] = moving ? step[a] * (d[a] > 0.0 ? (double)(c[a] + 1) - o[a] : o[a] - (double)c[a]) : 1000000000.0;
  }
  if (!(reach >= 0.0)) return;
  for (;;) {
    int b = block(c[0], c[1], c[2]);
    if (solid(b) && !halved(b) && !farm(b) && !chest(b) && !panel(b) && !wide(b)) {
      state[5] = 1;
      for (int a = 0; a < 3; a++) { state[6 + a] = (double)c[a]; state[9 + a] = (double)p[a]; }
      return;
    }
    int normal[3];
    if ((thin(b) || halved(b) || farm(b) || chest(b) || panel(b) || wide(b) || b == FIRE) && hitThin(b, o, d, c, reach, normal)) {
      state[5] = 1;
      for (int a = 0; a < 3; a++) { state[6 + a] = (double)c[a]; state[9 + a] = (double)(c[a] + (b == FIRE ? 0 : normal[a])); }   // 点着火放方块时直接顶掉火
      return;
    }
    int k = next[0] < next[1] ? (next[0] < next[2] ? 0 : 2) : (next[1] < next[2] ? 1 : 2);
    for (int a = 0; a < 3; a++) p[a] = c[a];
    double t = next[k];
    c[k] += s[k]; next[k] = t + step[k];
    if (!(t <= reach)) return;
  }
}
double EXPORT(camera_dist)(double ox, double oy, double oz, double dx, double dy, double dz, double most) {
  if (!(most >= 0.1)) return most;
  for (double t = 0.1; t <= most; t = t + 0.1) {
    double x = dx * t + ox, y = dy * t + oy, z = dz * t + oz;
    for (int k = 0; k < 8; k++) {
      int cx = floorInt(x + (k & 1 ? 0.15 : -0.15)), cy = floorInt(y + (k & 2 ? 0.15 : -0.15)), cz = floorInt(z + (k & 4 ? 0.15 : -0.15));
      int b = block(cx, cy, cz);
      if (halved(b) && (y + (k & 2 ? 0.15 : -0.15) - cy > 0.5) == (b == SLAB)) continue;
      if (farm(b) && y + (k & 2 ? 0.15 : -0.15) - cy > 0.9375) continue;
      if (panel(b)) {
        double q[3] = { x + (k & 1 ? 0.15 : -0.15) - cx, y + (k & 2 ? 0.15 : -0.15) - cy, z + (k & 4 ? 0.15 : -0.15) - cz };
        if (q[0] < forms[b][0] / 16.0 || q[0] > forms[b][3] / 16.0 || q[2] < forms[b][2] / 16.0 || q[2] > forms[b][5] / 16.0) continue;
      }
      if (b == IRON_DOOR || stair(b) || b == SLABS || b == REPEATER || b == BED) {
        const struct Form *f = formOf(b, extAt(cx, cy, cz));
        double q[3] = { (x + (k & 1 ? 0.15 : -0.15) - cx) * 16, (y + (k & 2 ? 0.15 : -0.15) - cy) * 16, (z + (k & 4 ? 0.15 : -0.15) - cz) * 16 };
        int in = 0;
        for (int n = 0; n < f->n; n++) { const u8 *g = f->box[n]; in |= q[0] >= g[0] && q[0] <= g[3] && q[1] >= g[1] && q[1] <= g[4] && q[2] >= g[2] && q[2] <= g[5]; }
        if (!in) continue;
      }
      if (solid(b) && b != GLASS) return t + -0.1;   // 镜头能穿过玻璃
    }
  }
  return most;
}

// ---- 碰撞 ----
// 所有会动的东西（玩家、生物、掉落物、经验球、TNT、粒子）用同一套：把要经过的地方有碰撞的方块收成一张盒子的表，再逐轴求能走多远
// 外形以 1/16 格为单位；kinds：1 整块，2 外形不满一格，4 流体或火
static void add(struct Form *f, int x0, int y0, int z0, int x1, int y1, int z1) { u8 *g = f->box[f->n++]; g[0] = x0; g[1] = y0; g[2] = z0; g[3] = x1; g[4] = y1; g[5] = z1; }
static void wideShapes(void) {
  static const u8 RIGHT[4] = { 3, 2, 0, 1 }, HALF[4][4] = { { 0, 0, 16, 8 }, { 0, 8, 16, 16 }, { 0, 0, 8, 16 }, { 8, 0, 16, 16 } };   // 北南西东各半格：x0 z0 x1 z1
  for (int e = 0; e < 40; e++) {
    struct Form *f = &stairForm[e];
    int d = e & 3, top = e >> 2 & 1, shape = e >> 3, y0 = top ? 0 : 8, y1 = y0 + 8, r = RIGHT[d], l = r ^ 1;
    add(f, 0, top ? 8 : 0, 0, 16, top ? 16 : 8, 16);
    const u8 *h = HALF[d], *back = HALF[d ^ 1], *side = HALF[shape == 1 || shape == 3 ? l : r];
    if (shape < 3) add(f, h[0], y0, h[1], h[2], y1, h[3]);
#define LOW(a, b) ((a) < (b) ? (a) : (b))
#define TOP(a, b) ((a) > (b) ? (a) : (b))
    if (shape) { const u8 *k = shape < 3 ? back : h; add(f, TOP(k[0], side[0]), y0, TOP(k[1], side[1]), LOW(k[2], side[2]), y1, LOW(k[3], side[3])); }
    int o = 0;
    for (int n = 0; n < f->n; n++) for (int k = 0; k < 8; k++) { const u8 *g = f->box[n]; int x = (k & 1) * 8 + 4, y = (k >> 1 & 1) * 8 + 4, z = (k >> 2) * 8 + 4; if (x > g[0] && x < g[3] && y > g[1] && y < g[4] && z > g[2] && z < g[5]) o |= 1 << k; }
    stairOct[e] = o;
  }
  for (int e = 40; e < 256; e++) { stairForm[e] = stairForm[e % 40]; stairOct[e] = stairOct[e % 40]; }
  for (int n = 0; n < 24; n++) {
    int d = n >= 16 ? n & 3 : !(n & 4) ? n & 3 : n & 8 ? RIGHT[n & 3] ^ 1 : RIGHT[n & 3];
    add(&doorForm[n], d == 2 ? 13 : 0, 0, d == 0 ? 13 : 0, d == 3 ? 3 : 16, 16, d == 1 ? 3 : 16);
  }
  for (int e = 0; e < 16; e++) {   // 栅栏门：开着没有碰撞，关着和栅栏一样高 1.5 格；玻璃板、铁栏杆：中间一根，加上连着的几边
    if (!(e & 4)) { if ((e & 3) < 2) add(&gateForm[e], 0, 0, 6, 16, 24, 10); else add(&gateForm[e], 6, 0, 0, 10, 24, 16); }
    if (e < 8) { if ((e & 3) < 2) add(&gateLook[e], 0, 0, 6, 16, 16, 10); else add(&gateLook[e], 6, 0, 0, 10, 16, 16); }
    add(&paneForm[e], 7, 0, e & 1 ? 0 : 7, 9, 16, e & 2 ? 16 : 9);
    if (e & 12) add(&paneForm[e], e & 4 ? 0 : 7, 0, 7, e & 8 ? 16 : 9, 16, 9);
  }
  for (int e = 0; e < 32; e++) {   // 藤蔓：贴着哪几面就有哪几片
    struct Form *f = &vineForm[e];
    if (!e) add(f, 0, 0, 0, 16, 16, 16);
    if (e & 1) add(f, 0, 0, 0, 16, 16, 1);
    if (e & 2) add(f, 0, 0, 15, 16, 16, 16);
    if (e & 4) add(f, 0, 0, 0, 1, 16, 16);
    if (e & 8) add(f, 15, 0, 0, 16, 16, 16);
    if (e & 16) add(f, 0, 15, 0, 16, 16, 16);
  }
  for (int e = 0; e < 8; e++) add(&stemForm[e], 7, 0, 7, 9, e * 2 + 2, 9);
  add(&stemForm[8], 6, 0, 0, 10, 10, 10); add(&stemForm[9], 6, 0, 6, 10, 10, 16); add(&stemForm[10], 0, 0, 6, 10, 10, 10); add(&stemForm[11], 6, 0, 6, 16, 10, 10);
  for (int e = 0; e < 48; e++) {   // 活塞：收着是整块，伸出去的底座厚 12；头是一片厚 4 的板加一根杆
    struct Form *f = &pistonForm[e];
    int d = (e & 7) % 6, a = d < 2 ? 1 : d < 4 ? 2 : 0, up = d & 1, lo[3] = { 0, 0, 0 }, hi[3] = { 16, 16, 16 }, l2[3] = { 6, 6, 6 }, h2[3] = { 10, 10, 10 };
    if (e < 32) { if (e & 8) { if (up) hi[a] = 12; else lo[a] = 4; } add(f, lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]); continue; }
    if (up) { lo[a] = 12; l2[a] = 0; h2[a] = 12; } else { hi[a] = 4; l2[a] = 4; h2[a] = 16; }
    add(f, lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]); add(f, l2[0], l2[1], l2[2], h2[0], h2[1], h2[2]);
  }
  for (int e = 0; e < 32; e++) {   // 活板门：关着是贴着上面或下面的一片，开着时竖起来贴着后面那条边
    int d = e & 3, y = e & 4 ? 13 : 0;
    if (e & 8) add(&trapForm[e], d == 2 ? 13 : 0, 0, d == 0 ? 13 : 0, d == 3 ? 3 : 16, 16, d == 1 ? 3 : 16); else add(&trapForm[e], 0, y, 0, 16, y + 3, 16);
  }
  for (int e = 0; e < 256; e++) {
    int d = e & 3, k = (e >> 2 & 3) % 3, far = !(d & 1), t = e & 16 ? 1 : 2;   // far：贴着坐标大的那一侧
    struct Form *f = &leverForm[e], *b = &buttonForm[e];
    if (!k) {
      if (d < 2) { add(f, 5, 4, far ? 10 : 0, 11, 12, far ? 16 : 6); add(b, 5, 6, far ? 16 - t : 0, 11, 10, far ? 16 : t); }
      else { add(f, far ? 10 : 0, 4, 5, far ? 16 : 6, 12, 11); add(b, far ? 16 - t : 0, 6, 5, far ? 16 : t, 10, 11); }
    } else {
      int y = k == 1 ? 0 : 10, by = k == 1 ? 0 : 16 - t;
      if (d < 2) { add(f, 5, y, 4, 11, y + 6, 12); add(b, 5, by, 6, 11, by + t, 10); }
      else { add(f, 4, y, 5, 12, y + 6, 11); add(b, 6, by, 5, 10, by + t, 11); }
    }
  }
  add(&plateForm, 1, 0, 1, 15, 1, 15);
  for (int e = 0; e < 8; e++) { add(&snowForm[e], 0, 0, 0, 16, e * 2 + 2, 16); if (e) add(&snowBody[e], 0, 0, 0, 16, e * 2, 16); }
  for (int e = 0; e < 16; e++) for (int k = 0; k < 2; k++) {
    struct Form *f = k ? &fenceBody[e] : &fenceForm[e];
    int t = k ? 24 : 16;
    add(f, 6, 0, e & 1 ? 0 : 6, 10, t, e & 2 ? 16 : 10);
    if (e & 12) add(f, e & 4 ? 0 : 6, 0, 6, e & 8 ? 16 : 10, t, 10);
  }
  add(&portalForm[0], 0, 0, 6, 16, 16, 10); add(&portalForm[1], 6, 0, 0, 10, 16, 16);
  for (int e = 0; e < 7; e++) add(&cakeForm[e], 1 + e * 2, 0, 1, 15, 8, 15);
  for (int e = 0; e < 8; e++) {   // 腿在远离另一半的那一头
    struct Form *f = &bedForm[e];
    int w = (e & 3) ^ (e & 4 ? 0 : 1), lo = w & 1 ? 13 : 0;   // 腿靠哪边：北南西东
    add(f, 0, 3, 0, 16, 9, 16);
    for (int k = 0; k < 2; k++) { int o = k * 13; if (w < 2) add(f, o, 0, lo, o + 3, 3, lo + 3); else add(f, lo, 0, o, lo + 3, 3, o + 3); }
  }
  add(&slabForm[0], 0, 0, 0, 16, 8, 16); add(&slabForm[1], 0, 8, 0, 16, 16, 16); add(&repeaterForm, 0, 0, 0, 16, 2, 16);
  add(&wholeForm, 0, 0, 0, 16, 16, 16);
  add(&miscForm[0], 2, 0, 2, 14, 12, 14); add(&miscForm[1], 0, 0, 0, 16, 16, 16); add(&miscForm[2], 0, 0, 0, 16, 2, 16); add(&miscForm[3], 0, 0, 0, 16, 8, 16);
  add(&cactusForm, 1, 0, 1, 15, 16, 15); add(&cactusBody, 1, 0, 1, 15, 15, 15); add(&caneForm, 2, 0, 2, 14, 16, 14);
  for (int c = 0; c < 81; c++) {
    struct Form *f = &wireForm[c];
    int side[4] = { c % 3, c / 3 % 3, c / 9 % 3, c / 27 };
    add(f, 3, 0, 3, 13, 1, 13);
    for (int d = 0; d < 4; d++) if (side[d]) {
      add(f, d == 2 ? 0 : 3, 0, d == 0 ? 0 : 3, d == 3 ? 16 : 13, 1, d == 1 ? 16 : 13);
      if (side[d] == 2) add(f, d == 2 ? 0 : d == 3 ? 15 : 3, 0, d == 0 ? 0 : d == 1 ? 15 : 3, d == 3 ? 16 : d == 2 ? 1 : 13, 16, d == 1 ? 16 : d == 0 ? 1 : 13);
    }
  }
}
static void shapes(void) {
  static const u8 RIGHT[4] = { 3, 2, 0, 1 };
  wideShapes();
  for (int b = 0; b < 256; b++) {
    u8 *f = forms[b];
    f[0] = f[1] = f[2] = 0; f[3] = f[4] = f[5] = 16;
    int part = halved(b) || farm(b) || chest(b) || panel(b) || b == IRON_DOOR || stair(b) || b == CACTUS || b == FENCE || b == SOUL_SAND || b == CAKE || b == SLABS || b == REPEATER || b == BED;
    kinds[b] = b == SNOW ? 2 : solid(b) ? part ? 2 : 1 : fluid(b) || b == FIRE || b == MISC ? 4 : 0;
    if (b == SLAB) f[4] = 8;
    if (b == SLAB_TOP) f[1] = 8;
    if (farm(b)) f[4] = 15;
    if (b == SOUL_SAND) f[4] = 14;
    if (rail(b)) f[4] = b >= RAIL + 2 && b < RAIL + 6 ? 8 : 2;   // 只用来瞄准，没有碰撞
    if (panel(b)) {   // 朝哪边，板子就贴在对面那条边上，厚 3
      int n = b - DOOR, d = b < DOOR ? b - LADDER : b >= DOOR_UP ? (b - DOOR_UP) & 3 : !(n & 4) ? n & 3 : n & 8 ? RIGHT[n & 3] ^ 1 : RIGHT[n & 3];
      if (d == 0) f[2] = 13; if (d == 1) f[5] = 3; if (d == 2) f[0] = 13; if (d == 3) f[3] = 3;
    }
    if (chest(b)) {   // 14x14x14，大箱子连着的那一边伸到头
      int face = (b - CHEST) & 3, type = (b - CHEST) >> 2, side = type == 1 ? RIGHT[face] : type == 2 ? RIGHT[face] ^ 1 : -1;
      f[0] = f[2] = 1; f[3] = f[5] = 15; f[4] = 14;
      if (side == 0) f[2] = 0; if (side == 1) f[5] = 16; if (side == 2) f[0] = 0; if (side == 3) f[3] = 16;
    }
  }
}
// 每段的碰撞位图：每行 16 格一个数。按段的版本号判断过没过期，方块一改就重做；整段是空的一眼就能跳过
struct Solid { const u8 *page; u32 stamp; int sec; u8 any; unsigned short full[256], part[256], wet[256]; };
static struct Solid solids[512];
static const struct Solid *solidOf(int sec) {
  const u8 *page = blockPage[sec];
  if (page == noLight) return 0;
  struct Solid *c = &solids[(u32)sec * 2654435761u >> 23];
  if (c->page == page && c->sec == sec && c->stamp == pageStamp[0][sec]) return c;
  c->page = page; c->sec = sec; c->stamp = pageStamp[0][sec];
  int any = 0;
  for (int r = 0; r < 256; r++) {
    int full = 0, part = 0, wet = 0;
    for (int x = 0; x < 16; x++) { int k = kinds[page[r * 16 + x]]; any |= k; full |= (k & 1) << x; part |= (k >> 1 & 1) << x; wet |= (k >> 2) << x; }
    c->full[r] = full; c->part[r] = part; c->wet[r] = wet;
  }
  c->any = any;
  return c;
}
// 某一格的方块；还没载入的地方当作石头，上下是空的
static inline int solidAt(int x, int y, int z) {
  int s = slotOf(x >> 4, z >> 4);
  if (s < 0) return 2;
  return (u32)(y - MINY) >= TALL ? 0 : blockPage[s * NY + ((y - MINY) >> 4)][((y - MINY) & 15) << 8 | (z & 15) << 4 | (x & 15)];
}

#define SIMD __attribute__((target("simd128")))
enum { BOXES = 1024, JOBS = 1024 };
static const double GAP = 1e-5;   // 容许这么大的舍入误差，贴着不算碰到
static double boxLo[3][BOXES + 2] __attribute__((aligned(16))), boxHi[3][BOXES + 2] __attribute__((aligned(16)));
static int boxes, extras;
static double extra[512][6];
int EXPORT(extra_ptr)(void) { return (int)extra; }
void EXPORT(set_extras)(int n) { extras = n; }
static inline int addBox(double x, double y, double z, const u8 *f) {
  if (boxes >= BOXES) return 0;
  int n = boxes++;
  boxLo[0][n] = x + f[0] / 16.0; boxLo[1][n] = y + f[1] / 16.0; boxLo[2][n] = z + f[2] / 16.0;
  boxHi[0][n] = x + f[3] / 16.0; boxHi[1][n] = y + f[4] / 16.0; boxHi[2][n] = z + f[5] / 16.0;
  return 1;
}
// 收集一片格子里的碰撞盒，表装不下时返回 0
static int collect(int x0, int y0, int z0, int x1, int y1, int z1) {
  static const u8 WHOLE[6] = { 0, 0, 0, 16, 16, 16 };
  boxes = 0;
  for (int cz = z0 >> 4; cz <= z1 >> 4; cz++) for (int cx = x0 >> 4; cx <= x1 >> 4; cx++) {
    int s = slotOf(cx, cz), xa = x0 > cx * 16 ? x0 : cx * 16, xb = x1 < cx * 16 + 15 ? x1 : cx * 16 + 15, za = z0 > cz * 16 ? z0 : cz * 16, zb = z1 < cz * 16 + 15 ? z1 : cz * 16 + 15;
    if (s < 0) {
      for (int y = y0; y <= y1; y++) for (int z = za; z <= zb; z++) for (int x = xa; x <= xb; x++) if (!addBox(x, y, z, WHOLE)) return 0;
      continue;
    }
    int mask = (2 << (xb & 15)) - (1 << (xa & 15)), low = y0 - 1 < MINY ? MINY : y0 - 1, high = y1 >= MINY + TALL ? MINY + TALL - 1 : y1;
    for (int y = low; y <= high; ) {
      int k = (y - MINY) >> 4, end = MINY + k * 16 + 15 < high ? MINY + k * 16 + 15 : high;
      const struct Solid *c = solidOf(s * NY + k);
      if (c && c->any & 3) for (; y <= end; y++) for (int z = za; z <= zb; z++) {
        int r = ((y - MINY) & 15) << 4 | (z & 15), full = y < y0 ? 0 : c->full[r] & mask, part = c->part[r] & mask;
        for (; full; full &= full - 1) if (!addBox(cx * 16 + __builtin_ctz(full), y, z, WHOLE)) return 0;
        for (; part; part &= part - 1) { int x = __builtin_ctz(part); int id = c->page[r << 4 | x];
          if (y < y0 && id != FENCE && id != IRON_DOOR) continue;
          if (id < WIDE) { if (!addBox(cx * 16 + x, y, z, forms[id])) return 0; continue; }
          const struct Form *f = formOf(id, extPage[s * NY + k][r << 4 | x]);
          for (int n = 0; n < f->n; n++) if (!addBox(cx * 16 + x, y, z, f->box[n])) return 0;
        }
      }
      y = end + 1;
    }
  }
  for (int i = 0; i < extras; i++) {
    const double *e = extra[i];
    if (e[3] < x0 - 1 || e[0] > x1 + 2 || e[4] < y0 - 1 || e[1] > y1 + 2 || e[5] < z0 - 1 || e[2] > z1 + 2) continue;
    if (boxes >= BOXES) return 0;
    for (int a = 0; a < 3; a++) { boxLo[a][boxes] = e[a]; boxHi[a][boxes] = e[a + 3]; }
    boxes++;
  }
  if (boxes & 1) { boxLo[0][boxes] = 1e300; boxHi[0][boxes] = -1e300; boxLo[1][boxes] = boxLo[2][boxes] = boxHi[1][boxes] = boxHi[2][boxes] = 0; }   // 两个一组，凑成偶数
  return 1;
}
static double boxA[3], boxB[3];   // 正在移动的盒子
static int listed;                // 表里已经有这次要经过的所有盒子
// 沿一个轴最多能走多远：每次比两个盒子
SIMD static double along(int a, double d) {
  int b = (a + 1) % 3, c = (a + 2) % 3;
  const v128_t gap = wasm_f64x2_splat(-GAP), none = wasm_f64x2_splat(1e300);
  const v128_t b0 = wasm_f64x2_splat(boxA[b] + GAP), b1 = wasm_f64x2_splat(boxB[b] - GAP), c0 = wasm_f64x2_splat(boxA[c] + GAP), c1 = wasm_f64x2_splat(boxB[c] - GAP), edge = wasm_f64x2_splat(d > 0 ? boxB[a] : boxA[a]);
  v128_t best = none;
  for (int i = 0; i < boxes; i += 2) {
    v128_t hit = wasm_v128_and(wasm_v128_and(wasm_f64x2_gt(wasm_v128_load(&boxHi[b][i]), b0), wasm_f64x2_lt(wasm_v128_load(&boxLo[b][i]), b1)),
      wasm_v128_and(wasm_f64x2_gt(wasm_v128_load(&boxHi[c][i]), c0), wasm_f64x2_lt(wasm_v128_load(&boxLo[c][i]), c1)));
    v128_t dist = d > 0 ? wasm_f64x2_sub(wasm_v128_load(&boxLo[a][i]), edge) : wasm_f64x2_sub(edge, wasm_v128_load(&boxHi[a][i]));
    best = wasm_f64x2_pmin(best, wasm_v128_bitselect(dist, none, wasm_v128_and(hit, wasm_f64x2_ge(dist, gap))));
  }
  double p = wasm_f64x2_extract_lane(best, 0), q = wasm_f64x2_extract_lane(best, 1), near = p < q ? p : q;
  return near < __builtin_fabs(d) ? d > 0 ? near : -near : d;
}
static double axis(int a, double d) {
  if (d == 0) return 0;
  if (listed) return boxes ? along(a, d) : d;
  // 一次走得太远：一层一层往前找，碰到就停
  int lo[3], hi[3], s = d > 0 ? 1 : -1;
  for (int i = 0; i < 3; i++) { lo[i] = floorInt(boxA[i] + GAP); hi[i] = floorInt(boxB[i] - GAP); }
  double edge = d > 0 ? boxB[a] : boxA[a];
  int from = floorInt(edge - s * GAP), to = floorInt(edge + d);
  for (int i = from; s > 0 ? i <= to : i >= to; i += s) {
    lo[a] = hi[a] = i;
    collect(lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);
    double got = boxes ? along(a, d) : d;
    if (got != d) return got;
  }
  return d;
}
// 先列好这一片的盒子：盒子本身加上移动 v 扫过的地方
static void sweep(const double *lo, const double *hi, double x, double y, double z) {
  double v[3] = { x, y, z }, cells = 1;
  int a[3], b[3];
  for (int i = 0; i < 3; i++) {
    a[i] = floorInt(lo[i] + (v[i] < 0 ? v[i] : 0) - GAP); b[i] = floorInt(hi[i] + (v[i] > 0 ? v[i] : 0) + GAP);
    cells *= (double)b[i] - a[i] + 1;
  }
  listed = cells <= 4096 && collect(a[0], a[1], a[2], b[0], b[1], b[2]);
}
// 先竖直，再按水平分量较大的轴优先
static void run(const double *lo, const double *hi, double x, double y, double z, double *got) {
  double v[3] = { x, y, z };
  for (int i = 0; i < 3; i++) { boxA[i] = lo[i]; boxB[i] = hi[i]; }
  int side = __builtin_fabs(x) < __builtin_fabs(z) ? 2 : 0, order[3] = { 1, side, 2 - side };
  for (int k = 0; k < 3; k++) { int i = order[k]; double g = axis(i, v[i]); got[i] = g; boxA[i] += g; boxB[i] += g; }
}
static inline double flat(const double *g) { return g[0] * g[0] + g[2] * g[2]; }
// 一次移动（原版 Entity.collide）。被挡住又站着（或正好落地）时，把旁边每个盒子的顶面、底面都当成可能的台阶高度，从低到高试，第一个能走得更远的就用它
static void collide(const double *lo, const double *hi, const double *v, int ground, double step, double *got) {
  sweep(lo, hi, v[0], v[1], v[2]);
  run(lo, hi, v[0], v[1], v[2], got);
  int landed = v[1] < 0 && got[1] != v[1];
  if (!(step > 0) || !(ground || landed) || (got[0] == v[0] && got[2] == v[2])) return;
  double a[3], b[3], fall = landed ? got[1] : 0, heights[32];
  for (int i = 0; i < 3; i++) { a[i] = lo[i]; b[i] = hi[i]; }
  a[1] += fall; b[1] += fall;
  sweep(a, b, v[0], step, v[2]);
  if (!listed) return;
  int n = 0;
  float moved = (float)got[1];
  for (int i = 0; i < boxes; i++) for (int end = 0; end < 2; end++) {
    if (boxLo[0][i] > 1e299) continue;
    float h = (float)((end ? boxHi : boxLo)[1][i] - a[1]);
    if (h < 0 || h == moved || h > (float)step) continue;
    int k = n;
    while (k && heights[k - 1] > h) k--;
    if (k && heights[k - 1] == h || n == 32) continue;
    for (int j = n++; j > k; j--) heights[j] = heights[j - 1];
    heights[k] = h;
  }
  for (int k = 0; k < n; k++) {
    double other[3];
    run(a, b, v[0], heights[k], v[2], other);
    if (flat(other) > flat(got)) { got[0] = other[0]; got[1] = other[1] + fall; got[2] = other[2]; return; }
  }
}
// 一批移动。每份 16 个数：0-5 盒子，6-8 想走多远，9 最高能上多高的台阶（0 = 不会上），10 是不是站在地上；11-13 实际走了多远，14 起点卡在方块里（15 = 1 时才看，卡住的不移动）
static double jobs[JOBS][16];
int EXPORT(jobs_ptr)(void) { return (int)jobs; }
int EXPORT(box_blocked)(double x0, double y0, double z0, double x1, double y1, double z1) {
  int xa = floorInt(x0 + GAP), ya = floorInt(y0 + GAP), za = floorInt(z0 + GAP), xb = floorInt(x1 - GAP), yb = floorInt(y1 - GAP), zb = floorInt(z1 - GAP);
  for (int cz = za >> 4; cz <= zb >> 4; cz++) for (int cx = xa >> 4; cx <= xb >> 4; cx++) {
    int s = slotOf(cx, cz), a = xa > cx * 16 ? xa : cx * 16, b = xb < cx * 16 + 15 ? xb : cx * 16 + 15, c = za > cz * 16 ? za : cz * 16, d = zb < cz * 16 + 15 ? zb : cz * 16 + 15;
    if (s < 0) { if (ya <= yb && a <= b && c <= d) return 1; continue; }
    int mask = (2 << (b & 15)) - (1 << (a & 15));
    for (int y = ya - 1 < MINY ? MINY : ya - 1; y <= yb && y < MINY + TALL; y++) {   // 下面一层只看栅栏
      const struct Solid *o = solidOf(s * NY + ((y - MINY) >> 4));
      if (!o || !(o->any & 3)) { y |= 15; continue; }
      for (int z = c; z <= d; z++) {
        int r = ((y - MINY) & 15) << 4 | (z & 15), part = o->part[r] & mask;
        if (y >= ya && o->full[r] & mask) return 1;
        for (; part; part &= part - 1) {
          int i = __builtin_ctz(part), x = cx * 16 + i;
          int id = o->page[r << 4 | i], n = 1;
          if (y < ya && id != FENCE && id != IRON_DOOR) continue;
          const u8 *f = forms[id];
          if (id >= WIDE) { const struct Form *g = formOf(id, extPage[o->sec][r << 4 | i]); n = g->n; f = g->box[0]; }
          for (; n--; f += 6) if (x0 + GAP < x + f[3] / 16.0 && x1 - GAP > x + f[0] / 16.0 && y0 + GAP < y + f[4] / 16.0 && y1 - GAP > y + f[1] / 16.0 && z0 + GAP < z + f[5] / 16.0 && z1 - GAP > z + f[2] / 16.0) return 1;
        }
      }
    }
  }
  return 0;
}
void EXPORT(move_batch)(int n) {
  for (int i = 0; i < n; i++) {
    double *j = jobs[i];
    if (j[15] && (j[14] = box_blocked(j[0] + 1e-7, j[1] + 1e-7, j[2] + 1e-7, j[3] - 1e-7, j[4] - 1e-7, j[5] - 1e-7))) { j[11] = j[12] = j[13] = 0; continue; }
    collide(j, j + 3, j + 6, j[10] != 0, j[9], j + 11);
  }
}
double EXPORT(slide_axis)(double x0, double y0, double z0, double x1, double y1, double z1, int a, double d) {
  boxA[0] = x0; boxA[1] = y0; boxA[2] = z0; boxB[0] = x1; boxB[1] = y1; boxB[2] = z1;
  sweep(boxA, boxB, a == 0 ? d : 0, a == 1 ? d : 0, a == 2 ? d : 0);
  return axis(a, d);
}
// 盒子碰到了哪些：1 水，2 熔岩，4 火，8 可能有蜘蛛网
int EXPORT(box_wet)(double x0, double y0, double z0, double x1, double y1, double z1) {
  int xa = floorInt(x0), ya = floorInt(y0), za = floorInt(z0), xb = floorInt(x1), yb = floorInt(y1), zb = floorInt(z1), got = 0;
  for (int cz = za >> 4; cz <= zb >> 4; cz++) for (int cx = xa >> 4; cx <= xb >> 4; cx++) {
    int s = slotOf(cx, cz), a = xa > cx * 16 ? xa : cx * 16, b = xb < cx * 16 + 15 ? xb : cx * 16 + 15, c = za > cz * 16 ? za : cz * 16, d = zb < cz * 16 + 15 ? zb : cz * 16 + 15;
    if (s < 0) continue;
    int mask = (2 << (b & 15)) - (1 << (a & 15));
    for (int y = ya < MINY ? MINY : ya; y <= yb && y < MINY + TALL; y++) {
      const struct Solid *o = solidOf(s * NY + ((y - MINY) >> 4));
      if (!o || !(o->any & 4)) { y |= 15; continue; }
      for (int z = c; z <= d; z++) {
        int r = ((y - MINY) & 15) << 4 | (z & 15);
        for (int w = o->wet[r] & mask; w; w &= w - 1) { int id = o->page[r << 4 | __builtin_ctz(w)]; got |= id == FIRE ? 4 : id == MISC ? 8 : hot(id) ? 2 : 1; }
      }
    }
  }
  return got;
}
void EXPORT(wet_batch)(int n) { for (int i = 0; i < n; i++) { double *j = jobs[i]; j[14] = box_wet(j[0], j[1], j[2], j[3], j[4], j[5]); } }

// ---- 视线：线段 o + t d（t 从 0 到 1）碰到第一个有碰撞的方块时的 t，没有是 -1 ----
static double rayForm(const double *o, const double *d, const int *c, const u8 *f) {
  double a = 0, b = 1;
  for (int i = 0; i < 3; i++) {
    double lo = c[i] + f[i] / 16.0, hi = c[i] + f[i + 3] / 16.0;
    if (__builtin_fabs(d[i]) < 1e-9) { if (o[i] < lo || o[i] > hi) return -1; continue; }
    double p = (lo - o[i]) / d[i], q = (hi - o[i]) / d[i];
    if (p > q) { double t = p; p = q; q = t; }
    if (p > a) a = p;
    if (q < b) b = q;
    if (a > b) return -1;
  }
  return a;
}
double EXPORT(ray_block)(double ox, double oy, double oz, double dx, double dy, double dz) {
  double o[3] = { ox, oy, oz }, d[3] = { dx, dy, dz }, inv[3], next[3], t = 0;
  int c[3], s[3];
  for (int i = 0; i < 3; i++) {
    int still = __builtin_fabs(d[i]) < 1e-9;
    c[i] = floorInt(o[i]); s[i] = d[i] > 0 ? 1 : d[i] < 0 ? -1 : 0;
    inv[i] = still ? 1e9 : 1 / __builtin_fabs(d[i]);
    next[i] = still ? 1e9 : (d[i] > 0 ? c[i] + 1 - o[i] : o[i] - c[i]) * inv[i];
  }
  for (int n = 0; ; n++) {
    int b = solidAt(c[0], c[1], c[2]), k = kinds[b];
    if (k == 1) return t;
    if (k == 2 && b >= WIDE) {
      const struct Form *f = formOf(b, extAt(c[0], c[1], c[2]));
      double near = 2;
      for (int i = 0; i < f->n; i++) { double at = rayForm(o, d, c, f->box[i]); if (at >= 0 && at < near) near = at; }
      if (near < 2) return near;
    } else if (k == 2) { double at = rayForm(o, d, c, forms[b]); if (at >= 0) return at; }
    if (n == 200) return -1;
    int a = next[0] < next[1] ? next[0] < next[2] ? 0 : 2 : next[1] < next[2] ? 1 : 2;
    t = next[a];
    if (t > 1) return -1;
    c[a] += s[a]; next[a] += inv[a];
  }
}
// 盒子上取 36 个点，有多少和 p 之间没有遮挡（爆炸用）
double EXPORT(exposure)(double x0, double y0, double z0, double x1, double y1, double z1, double px, double py, double pz) {
  int n = 0;
  for (int a = 0; a <= 2; a++) for (int b = 0; b <= 3; b++) for (int c = 0; c <= 2; c++) {
    double x = x0 + (x1 - x0) * (a / 2.0 * 0.98 + 0.01), y = y0 + (y1 - y0) * (b / 3.0 * 0.98 + 0.01), z = z0 + (z1 - z0) * (c / 2.0 * 0.98 + 0.01);
    if (ray_block(x, y, z, px - x, py - y, pz - z) < 0) n++;
  }
  return n / 36.0;
}

// ---- 空间哈希：实体按中心所在的 2x2x2 格分到桶里，同一桶的盒子排在一起，一次比两个 ----
enum { ENTS = 8192, BUCKETS = 4096 };
static double entBox[ENTS][6], entLo[3][ENTS + 2], entHi[3][ENTS + 2], entHalf[3];
static int entCell[ENTS][3], entId[ENTS], entHit[ENTS], entCount, entPair[ENTS * 4][2], entRow;
static int entFirst[BUCKETS + 1];
int EXPORT(ent_ptr)(void) { return (int)entBox; }
int EXPORT(ent_hit_ptr)(void) { return (int)entHit; }
int EXPORT(ent_pair_ptr)(void) { return (int)entPair; }
int EXPORT(ent_limit)(void) { return ENTS; }
static inline u32 bucketOf(int x, int y, int z) { return ((u32)x * 73856093u ^ (u32)y * 19349663u ^ (u32)z * 83492791u) * 2654435761u >> 20; }
void EXPORT(ent_build)(int n) {
  static int cell[ENTS][3];
  static unsigned short bucket[ENTS];
  entCount = n; entRow = 0;
  __builtin_memset(entFirst, 0, sizeof entFirst);
  entHalf[0] = entHalf[1] = entHalf[2] = 0;
  for (int i = 0; i < n; i++) {
    const double *b = entBox[i];
    for (int a = 0; a < 3; a++) { double half = (b[a + 3] - b[a]) * 0.5; if (half > entHalf[a]) entHalf[a] = half; cell[i][a] = floorInt((b[a] + b[a + 3]) * 0.25); }
    entFirst[(bucket[i] = bucketOf(cell[i][0], cell[i][1], cell[i][2])) + 1]++;
  }
  for (int i = 0; i < BUCKETS; i++) entFirst[i + 1] += entFirst[i];
  static int at[BUCKETS];
  __builtin_memcpy(at, entFirst, sizeof at);
  for (int i = 0; i < n; i++) {
    int k = at[bucket[i]]++;
    entId[k] = i;
    for (int a = 0; a < 3; a++) { entCell[k][a] = cell[i][a]; entLo[a][k] = entBox[i][a]; entHi[a][k] = entBox[i][a + 3]; }
  }
}
// 一段连着的盒子里和 q 重叠的（贴着不算）记到 entHit。c 不为空时，只要中心在这一格的（别的格子可能碰巧分到同一个桶）
SIMD static int scan(int from, int to, const double *q, const int *c, int n) {
  for (int i = from; i < to; i += 2) {
    v128_t hit = wasm_i64x2_splat(-1);
    for (int a = 0; a < 3; a++) hit = wasm_v128_and(hit, wasm_v128_and(wasm_f64x2_lt(wasm_v128_load(&entLo[a][i]), wasm_f64x2_splat(q[a + 3])), wasm_f64x2_gt(wasm_v128_load(&entHi[a][i]), wasm_f64x2_splat(q[a]))));
    int bits = wasm_i64x2_bitmask(hit);
    for (int k = 0; k < 2; k++) if (bits >> k & 1 && i + k < to) {
      const int *e = entCell[i + k];
      if (!c || (e[0] == c[0] && e[1] == c[1] && e[2] == c[2])) entHit[n++] = entId[i + k];
    }
  }
  return n;
}
static int query(const double *q) {
  int a[3], b[3], n = 0;
  double cells = 1;
  for (int i = 0; i < 3; i++) { a[i] = floorInt((q[i] - entHalf[i]) * 0.5 - 1e-6); b[i] = floorInt((q[i + 3] + entHalf[i]) * 0.5 + 1e-6); cells *= (double)b[i] - a[i] + 1; }
  if (cells * 2 > entCount) n = scan(0, entCount, q, 0, 0);
  else for (int y = a[1]; y <= b[1]; y++) for (int z = a[2]; z <= b[2]; z++) for (int x = a[0]; x <= b[0]; x++) {
    int k = bucketOf(x, y, z), c[3] = { x, y, z };
    if (entFirst[k] < entFirst[k + 1]) n = scan(entFirst[k], entFirst[k + 1], q, c, n);
  }
  // 按编号从小到大，和一个个找的先后一样
  if (n < 24) for (int i = 1; i < n; i++) { int v = entHit[i], j = i; while (j && entHit[j - 1] > v) { entHit[j] = entHit[j - 1]; j--; } entHit[j] = v; }
  else {
    static u32 bits[ENTS / 32];
    for (int i = 0; i < n; i++) bits[entHit[i] >> 5] |= 1u << (entHit[i] & 31);
    n = 0;
    for (int w = 0; w < ENTS / 32; w++) { for (u32 v = bits[w]; v; v &= v - 1) entHit[n++] = w * 32 + __builtin_ctz(v); bits[w] = 0; }
  }
  return n;
}
int EXPORT(ent_query)(double x0, double y0, double z0, double x1, double y1, double z1) { double q[6] = { x0, y0, z0, x1, y1, z1 }; return query(q); }
// 所有重叠的 (i, j)，i < j，按先后排好。放不下时先返回一部分，接着再要；返回 0 就是没有了
int EXPORT(ent_pairs)(void) {
  int n = 0;
  for (; entRow < entCount; entRow++) {
    int k = query(entBox[entRow]), more = 0;
    for (int i = 0; i < k; i++) more += entHit[i] > entRow;
    if (n + more > ENTS * 4) return n;
    for (int i = 0; i < k; i++) if (entHit[i] > entRow) { entPair[n][0] = entRow; entPair[n++][1] = entHit[i]; }
  }
  return n;
}

// ---- 区块段网格 ----
// 面的顺序 +X -X +Y -Y +Z -Z；每面四个角及其贴图角 UV = (0,1) (1,1) (1,0) (0,0)
static const u8 FACES[6][4][3] = {
  {{1,0,1},{1,0,0},{1,1,0},{1,1,1}}, {{0,0,0},{0,0,1},{0,1,1},{0,1,0}}, {{0,1,1},{1,1,1},{1,1,0},{0,1,0}},
  {{0,0,0},{1,0,0},{1,0,1},{0,0,1}}, {{0,0,1},{1,0,1},{1,1,1},{0,1,1}}, {{1,0,0},{0,0,0},{0,1,0},{1,1,0}} };
static const u8 FIRST[6] = { 1, 1, 0, 0, 0, 1 }, ORDER[4] = { 3, 0, 1, 2 };   // 两个三角形是 0 1 2 和 0 2 3
static const u32 UV[4] = { 1u << 26, 1u << 25 | 1u << 26, 1u << 25, 0 };
// 正在建网格的段连同外面 2 格的方块和光照，先抄到这里，省得每次都去找区块
enum { PAD = 2, BOX = SEC + PAD * 2 };
static u8 nearB[BOX * BOX * BOX], nearL[BOX * BOX * BOX], nearG[BOX * BOX * BOX];
static int bx, by, bz;   // 这个盒子的最小角
static inline int spot(const int *p) { return ((p[1] - by) * BOX + p[2] - bz) * BOX + p[0] - bx; }
static void gather(int s, int y0) {
  bx = slotX[s] * 16 - PAD; by = y0 - PAD; bz = slotZ[s] * 16 - PAD;
  for (int k = 0; k < BOX; k++) for (int i = 0; i < BOX; i++) {
    int column = at(bx + i, MINY, bz + k);
    for (int j = 0; j < BOX; j++) {
      int o = (j * BOX + k) * BOX + i, y = by + j - MINY;
      if (column < 0 || y >= TALL) { nearB[o] = nearG[o] = 0; nearL[o] = 15; continue; }
      if (y < 0) { int l = lightOf(SKY, column); nearB[o] = nearG[o] = 0; nearL[o] = l == SOLID ? 0 : l; continue; }   // 世界底部以下取同一列最底层的亮度
      int c = column + y * 256;
      nearB[o] = blockOf(c); nearL[o] = lightOf(SKY, c); nearG[o] = lightOf(GLOW, c);
    }
  }
}
static inline int cell(const int *p) { return nearL[spot(p)]; }
static inline int shut(const int *p) { int b = nearB[spot(p)]; return solid(b) && b != GLASS && !halved(b) && !farm(b) && !chest(b) && !panel(b) && !wide(b); }   // 遮蔽：有完整碰撞的方块都算，包括树叶，玻璃除外
static inline int warm(const int *p) { return nearG[spot(p)]; }
// 实心格的亮度算 0。正前方任一种亮度大于 2 时，亮度为 0 的格子改用正前方的（原版 smoothBlend 的规则）
static inline int shine(int l, int front, int bright) { return l != SOLID && l ? l : bright ? front : 0; }

// 平滑光照：每个顶点取面前方那层的 4 格（正前、两边、对角）分别平均遮蔽和天空光。
// info：0-7 方块, 8-10 面, 16-17 遮蔽, 18-23 天空光 x4, 25-26 贴图角, 11-15 与 27 方块光 x4（低 5 位在前）, 28 正前方有树叶
// 视频设置：平滑光照、可透视树叶。改了以后所有段都要重建
static int smooth = 1, holes = 1;
void EXPORT(set_look)(int s, int h) {
  if (s == smooth && h == holes) return;
  smooth = s; holes = h;
  for (int i = 0; i < SECTIONS; i++) if (!dirty[i]) dirty[i] = DIRTY_LIGHT;
  __builtin_memset(dirtyChunk, 1, SLOTS);
}
// 埋在地下、六面都被挡光的方块包着的段，一个面也看不到
static int buried(int s, int k) {
  int i = s * NY + k;
  if (openCells[i] || !k || k == NY - 1 || openCells[i - 1] || openCells[i + 1]) return 0;
  for (int n = 0; n < 4; n++) if (links[s][n] < 0 || openCells[links[s][n] * NY + k]) return 0;
  return 1;
}
// ---- 遮挡剔除 ----
// 视线是直的，在一段里只会朝固定的三个方向走（x、y、z 各选一边），所以连通关系按视线朝向分开算：
// 四份对应 +x 配上下南北的四种搭配，相反的朝向把进和出倒过来就是。每份 9 位：从轴 a 那面进来、从轴 b 那面出去是第 a * 3 + b 位
static u8 blocks[256], blocksKnown;   // 哪些编号完全挡光
static void openRows(const u8 *b, unsigned short rows[16][16]) {   // 每行 16 格，不挡光的是 1
  if (!blocksKnown) { for (int k = 0; k < 256; k++) blocks[k] = opaque(k); blocksKnown = 1; }
  for (int y = 0; y < 16; y++) for (int z = 0; z < 16; z++, b += 16) {
    u32 bits = 0;
    for (int x = 0; x < 16; x++) bits |= (u32)!blocks[b[x]] << x;
    rows[y][z] = bits;
  }
}
// 一行里从 from 开始往 +x 走，能走到哪些格子
static inline u32 ripple(u32 open, u32 from) { from &= open; return (open & ~(open + from)) | from; }
static void trace(int i) {
  unsigned short *see = sight[i];
  for (int q = 0; q < 4; q++) see[q] = openCells[i] ? 511 : 0;
  if (!openCells[i] || openCells[i] > 4096 - 256) return;   // 挡光的不到 256 格，挡不断任何两面
  static unsigned short rows[16][16];
  openRows(blockPage[i], rows);
  for (int q = 0; q < 4; q++) {
    u32 before[16][3], all = 0;
    __builtin_memset(before, 0, sizeof before);
    for (int j = 0; j < 16; j++) {
      int y = q & 1 ? 15 - j : j;
      u32 last[3] = { 0, 0, 0 };
      for (int k = 0; k < 16; k++) {
        u32 open = rows[y][q & 2 ? 15 - k : k];
        for (int a = 0; a < 3; a++) {
          u32 r = ripple(open, before[k][a] | last[a] | (a == 0 ? 1 : (a == 1 ? j : k) == 0 ? 0xFFFF : 0));
          before[k][a] = last[a] = r;
          if (!r) continue;
          all |= ((r >> 15) | (j == 15 ? 2 : 0) | (k == 15 ? 4 : 0)) << a * 3;
        }
      }
    }
    see[q] = all;
  }
}
// 每帧从镜头所在的段出发，一层一层往外找看得到的段。朝向 o 的三位是 x、y、z 往负的方向走。段满足下面几条才算看得到：
// 从镜头出发、一直朝同一个朝向走能走到它；走到它的那条路上，视线的斜率有一段是全程都通的；它在视野和雾的范围里；
// 从镜头到它的路上，每隔一段距离截一个面，截面碰到的段里至少有一个看得到
enum { GRID = 40, SPAN = GRID * 2 + 1, FOG_CUT = 1, ROUND = 2, WET = 4, EXACT = 8 };
static struct Stop { v128_t low, high, low0, high0; int sec, dx, dy, dz; u32 reach; int dead; } stops[SECTIONS];   // low、high：斜率 y/(x+y)、z/(y+z)、x/(z+x) 的范围
static int stopCount, stopAt[SECTIONS], order[SECTIONS], drawn, looks[8];   // order：要画的段，由近到远。looks：统计
static u8 clearAt[SPAN][SPAN][NY];
static float planes[24];
static int home[3]; static float in_[3];   // 镜头；它在第几段；在段里的位置
static float farEnd, fogEnd; static int lookFlags;
int EXPORT(shown_ptr)(void) { return (int)shown; }
int EXPORT(drawable_ptr)(void) { return (int)drawable; }
int EXPORT(order_ptr)(void) { return (int)order; }
int EXPORT(planes_ptr)(void) { return (int)planes; }
int EXPORT(looks_ptr)(void) { return (int)looks; }
static inline int floorTo(double v) { int i = (int)v; return i > v ? i - 1 : i; }
static inline int iabs(int v) { return v < 0 ? -v : v; }
// 盒子（相对镜头）是不是有一部分在前 n 个裁剪面里面
static int within(float x, float y, float z, float w, float h, float d, int n) {
  for (const float *p = planes; n--; p += 4)
    if (p[0] * (p[0] > 0 ? x + w : x) + p[1] * (p[1] > 0 ? y + h : y) + p[2] * (p[2] > 0 ? z + d : z) + p[3] < 0) return 0;
  return 1;
}
static inline float gap(float lo, float size) { return lo > 0 ? lo : lo + size < 0 ? -lo - size : 0; }
static int inFog(float x, float y, float z) {   // 在雾看得透的范围里
  if (!(lookFlags & FOG_CUT)) return 1;
  float a = gap(x, SEC), b = gap(y, SEC), c = gap(z, SEC), flat = a * a + c * c;
  if (lookFlags & ROUND ? flat + b * b > farEnd * farEnd : flat > farEnd * farEnd || b > farEnd) return 0;
  if (fogEnd > 0 && !(lookFlags & WET && y + SEC + 1 > 0)) {
    a = gap(x - 1, SEC + 2); b = gap(y - 1, SEC + 2); c = gap(z - 1, SEC + 2);
    if (a * a + b * b + c * c > (fogEnd + 0.5f) * (fogEnd + 0.5f)) return 0;
  }
  return 1;
}
SIMD static struct Stop *meet(int sec, int dx, int dy, int dz) {   // 第一次碰到一段
  struct Stop *t = &stops[stopCount++];
  stopAt[sec] = stopCount;
  t->sec = sec; t->dx = dx; t->dy = dy; t->dz = dz; t->reach = 0;
  float x = dx * SEC - in_[0], y = dy * SEC - in_[1], z = dz * SEC - in_[2];
  t->dead = 1;
  if (!inFog(x, y, z)) { looks[1]++; return t; }
  // 紧挨着镜头的几段不看视野：视线可能在离镜头不到 0.05 格的地方擦过它们的角
  if ((iabs(dx) > 1 || iabs(dy) > 1 || iabs(dz) > 1) && !within(x - 1, y - 1, z - 1, SEC + 2, SEC + 2, SEC + 2, 4)) { looks[2]++; return t; }
  t->dead = 0;
  const float e = 0.02f, o[3] = { x, y, z }; const int d[3] = { dx, dy, dz };
  float lo[3], hi[3];
  for (int a = 0; a < 3; a++) {   // 到镜头的距离，不分正负
    float p = d[a] > 0 ? o[a] : d[a] < 0 ? -o[a] - SEC : 0, q = d[a] > 0 ? o[a] + SEC : d[a] < 0 ? -o[a] : in_[a] > 8 ? in_[a] : SEC - in_[a];
    lo[a] = p > e ? p - e : 0; hi[a] = q + e;
  }
  v128_t lx = wasm_f32x4_make(lo[0], lo[1], lo[2], 0), hx = wasm_f32x4_make(hi[0], hi[1], hi[2], 1), ly = wasm_f32x4_make(lo[1], lo[2], lo[0], 0), hy = wasm_f32x4_make(hi[1], hi[2], hi[0], 1);
  t->low0 = wasm_f32x4_div(ly, wasm_f32x4_add(hx, ly)); t->high0 = wasm_f32x4_div(hy, wasm_f32x4_add(lx, hy));
  return t;
}
SIMD static void arrive(struct Stop *t, v128_t low, v128_t high, u32 reach) {
  low = wasm_f32x4_pmax(low, t->low0); high = wasm_f32x4_pmin(high, t->high0);
  if (wasm_v128_any_true(wasm_f32x4_gt(low, high))) { looks[3]++; return; }
  if (t->reach) { low = wasm_f32x4_pmin(low, t->low); high = wasm_f32x4_pmax(high, t->high); }
  t->low = low; t->high = high; t->reach |= reach;
}
// 八个朝向各占三位：第 o 位挪到第 o * 3 位
static inline u32 octantBits(u32 v) { v = (v | v << 8) & 0xF00F; v = (v | v << 4) & 0xC30C3; return (v | v << 2) & 0x249249; }
static inline int exits(const unsigned short *see, int o, int in) {   // 朝向 o，从 in 的几面进来，能从哪几面出去
  int out = 0;
  if (o & 1) { int m = see[(~o >> 1) & 3]; for (int b = 0; b < 3; b++) if (m >> b * 3 & in) out |= 1 << b; }
  else { int m = see[(o >> 1) & 3]; for (int a = 0; a < 3; a++) if (in >> a & 1) out |= m >> a * 3 & 7; }
  return out;
}
SIMD static void onward(const struct Stop *p, const u8 *go) {   // go[方向]：从这面出去的有哪些朝向
  int slot = p->sec / NY, k = p->sec % NY;
  for (int d = 0; d < 6; d++) {
    if (!go[d]) continue;
    int axis = d >> 1, step = d & 1 ? -1 : 1, j;
    if (axis == 1) { if (k + step < 0 || k + step >= NY) continue; j = p->sec + step; }
    else { int n = links[slot][axis ? d - 2 : d]; if (n < 0) continue; j = n * NY + k; }
    struct Stop *t = stopAt[j] ? &stops[stopAt[j] - 1] : meet(j, p->dx + (axis == 0 ? step : 0), p->dy + (axis == 1 ? step : 0), p->dz + (axis == 2 ? step : 0));
    if (!t->dead) arrive(t, p->low, p->high, octantBits(go[d]) << axis);
  }
}
// 从镜头到这一段的路上，在 t 这么远处截一个面，截到的几段是不是全都看不到
SIMD static int shutAt(const int *d, float t) {
  int from[3], to[3];
  for (int a = 0; a < 3; a++) {
    float lo = in_[a] + (d[a] * SEC - in_[a]) * t;
    from[a] = floorTo((lo - 0.01f) / SEC); to[a] = floorTo((lo + SEC * t + 0.01f) / SEC);
  }
  for (int x = from[0]; x <= to[0]; x++) for (int z = from[2]; z <= to[2]; z++) {
    if (iabs(x) > GRID || iabs(z) > GRID) return 0;
    const u8 *column = clearAt[z + GRID][x + GRID];
    for (int y = from[1]; y <= to[1]; y++) { int k = home[1] + y; if ((u32)k >= NY || column[k] || (x == d[0] && y == d[1] && z == d[2])) return 0; }
    if (slotOf(home[0] + x, home[2] + z) < 0) return 0;   // 没载入的地方不知道，当作看得穿
  }
  return 1;
}
SIMD static int covered(const struct Stop *p) {
  const int d[3] = { p->dx, p->dy, p->dz };
  int ax = iabs(d[0]), ay = iabs(d[1]), az = iabs(d[2]), most = ax > ay ? ax : ay;
  if (az > most) most = az;
  if (most < 3 || most >= GRID) return 0;
  // 从这一段的正中往镜头走，每次一段远。正中碰到的那段看得到就不用再查旁边的（多数时候是这样）
  const float step = 1.0f / (float)most, far = 64;
  float x = d[0] + 0.5f + far, y = d[1] + 0.5f + far, z = d[2] + 0.5f + far;
  const float sx = (d[0] + 0.5f - in_[0] / SEC) * step, sy = (d[1] + 0.5f - in_[1] / SEC) * step, sz = (d[2] + 0.5f - in_[2] / SEC) * step;
  for (int i = most - 1; i > 0; i--) {
    x -= sx; y -= sy; z -= sz;
    int k = home[1] + (int)y - (int)far;
    if ((u32)k >= NY || clearAt[(int)z - (int)far + GRID][(int)x - (int)far + GRID][k]) continue;
    if (shutAt(d, i * step)) return 1;
  }
  return 0;
}
SIMD static void show(const struct Stop *p) {
  shown[p->sec] = 1;
  if (iabs(p->dx) <= GRID && iabs(p->dz) <= GRID) clearAt[p->dz + GRID][p->dx + GRID][p->sec % NY] = 1;
  if (drawable[p->sec] && within(p->dx * SEC - in_[0], p->dy * SEC - in_[1], p->dz * SEC - in_[2], SEC, SEC, SEC, 6)) order[drawn++] = p->sec;
}
// 镜头那一格能从所在的段的哪几面看出去，八个朝向分开算。格子和方块都没变就用上次的
static const u8 *exitsFrom(int cell) {
  static u8 out[8]; static int last = -1; static u32 stampThen; static const u8 *pageThen;
  int sec = cell >> 12;
  if (cell == last && pageThen == blockPage[sec] && stampThen == pageStamp[0][sec]) return out;
  last = cell; pageThen = blockPage[sec]; stampThen = pageStamp[0][sec];
  static unsigned short rows[16][16];
  openRows(blockPage[sec], rows);
  int x = cell & 15, z = cell >> 4 & 15, y = cell >> 8 & 15;
  for (int o = 0; o < 8; o++) {
    u32 before[16] = { 0 }, all = 0;
    for (int j = 0, y1 = y; y1 >= 0 && y1 < 16; y1 += o & 2 ? -1 : 1, j++) {
      u32 r = 0;
      for (int k = 0, z1 = z; z1 >= 0 && z1 < 16; z1 += o & 4 ? -1 : 1, k++) {
        u32 open = rows[y1][z1], start = j || k ? 0 : 1u << x;
        if (o & 1) { open = __builtin_bitreverse32(open) >> 16; start = __builtin_bitreverse32(start) >> 16; }
        before[k] = r = ripple(open, before[k] | r | start);
        if (r) all |= (r >> 15) | (y1 == (o & 2 ? 0 : 15) ? 2 : 0) | (z1 == (o & 4 ? 0 : 15) ? 4 : 0);
      }
    }
    out[o] = all;
  }
  return out;
}
SIMD static void leave(const struct Stop *p, const u8 *out) {   // out[朝向]：能从哪几面出去
  u8 go[6] = { 0 };
  for (int o = 0; o < 8; o++) for (int b = 0; b < 3; b++) if (out[o] >> b & 1) go[b * 2 + (o >> b & 1)] |= 1 << o;
  onward(p, go);
}
SIMD static void visit(int i) {
  struct Stop *p = &stops[i];
  if (p->dead || !p->reach) return;
  if (covered(p)) { looks[4]++; return; }
  show(p);
  u8 out[8];
  for (int o = 0; o < 8; o++) { int in = p->reach >> o * 3 & 7; out[o] = in ? exits(sight[p->sec], o, in) : 0; }
  leave(p, out);
}
// 镜头在世界上面或下面：最上（下）一层的段按离镜头几段分批加进来，和往里走的接上
SIMD static void enter(int ring, int k, int dy) {
  for (int dx = -ring; dx <= ring; dx++) for (int side = 0; side < 2; side++) {
    int dz = ring - iabs(dx);
    if (side) { if (!dz) continue; dz = -dz; }
    int slot = slotOf(home[0] + dx, home[2] + dz);
    if (slot < 0) continue;
    int sec = slot * NY + k, octants = 0;
    struct Stop *t = stopAt[sec] ? &stops[stopAt[sec] - 1] : meet(sec, dx, dy, dz);
    if (t->dead) continue;
    for (int o = 0; o < 8; o++) if ((o >> 1 & 1) == (dy < 0) && (!dx || (o & 1) == (dx < 0)) && (!dz || (o >> 2 & 1) == (dz < 0))) octants |= 1 << o;
    arrive(t, t->low0, t->high0, octantBits(octants) << 1);
  }
}
// 镜头在石头里，或者所在的区块没载入：不判断遮挡。先看整个区块在不在视野里，不在就跳过它的 24 段
SIMD static void scanAll(int slots) {
  static int count[256];
  __builtin_memset(count, 0, sizeof count);
  for (int s = 0; s < slots; s++) {
    if (slotOf(slotX[s], slotZ[s]) != s) continue;
    int dx = slotX[s] - home[0], dz = slotZ[s] - home[2];
    float x = dx * SEC - in_[0], z = dz * SEC - in_[2];
    if (!within(x, -home[1] * SEC - in_[1], z, SEC, TALL, SEC, 4)) continue;
    for (int k = 0; k < NY; k++) {
      int dy = k - home[1];
      float y = dy * SEC - in_[1];
      if (!within(x, y, z, SEC, SEC, SEC, 6)) continue;
      if (!inFog(x, y, z)) { looks[1]++; continue; }
      struct Stop *t = &stops[stopCount++];
      t->sec = s * NY + k; stopAt[t->sec] = stopCount; shown[t->sec] = 1;
      int far = iabs(dx) + iabs(dy) + iabs(dz);
      t->dx = far > 255 ? 255 : far;
      if (drawable[t->sec]) { count[t->dx]++; drawn++; }
    }
  }
  for (int i = 0, at = 0; i < 256; i++) { int n = count[i]; count[i] = at; at += n; }
  for (int i = 0; i < stopCount; i++) if (drawable[stops[i].sec]) order[count[stops[i].dx]++] = stops[i].sec;
}
// 返回要画几段。reach：渲染距离（格）；fog：雾在多远以外完全不透明，0 是没有这种雾；slots：用过的槽位数
SIMD int EXPORT(look)(double x, double y, double z, double reach, double fog, int flags, int slots) {
  for (int i = 0; i < stopCount; i++) { shown[stops[i].sec] = 0; stopAt[stops[i].sec] = 0; }
  __builtin_memset(looks, 0, sizeof looks);
  stopCount = drawn = 0; farEnd = (float)reach; fogEnd = (float)fog; lookFlags = flags;
  const double at_[3] = { x, y - MINY, z };
  for (int a = 0; a < 3; a++) { home[a] = floorTo(at_[a] / SEC); in_[a] = (float)(at_[a] - home[a] * SEC); }
  int slot = slotOf(home[0], home[2]), deep = home[1] < 0 ? -home[1] : home[1] >= NY ? home[1] - NY + 1 : 0, cell = slot < 0 ? -1 : at(floorTo(x), floorTo(y), floorTo(z));
  if (!deep && (cell < 0 || opaque(blockOf(cell)))) { scanAll(slots); return drawn; }
  __builtin_memset(clearAt, 0, sizeof clearAt);
  int head = 0;
  if (!deep) {
    struct Stop *p = meet(cell >> 12, 0, 0, 0);
    head = 1;
    p->low = wasm_f32x4_splat(0); p->high = wasm_f32x4_splat(1);
    show(p);
    if (flags & EXACT) leave(p, exitsFrom(cell));
    else { u8 out[8]; for (int o = 0; o < 8; o++) out[o] = exits(sight[p->sec], o, 7); leave(p, out); }   // 刚改过、还没重建好：画面上还是旧的，按旧的连通关系来
  }
  for (int ring = 0;; ring++) {
    if (deep && ring <= GRID * 2) enter(ring, home[1] < 0 ? 0 : NY - 1, home[1] < 0 ? deep : -deep);
    int end = stopCount;
    if (head == end && (!deep || ring > GRID * 2)) break;
    for (; head < end; head++) visit(head);
  }
  looks[0] = stopCount;
  return drawn;
}
// i = 槽位 * 24 + 第几段
// 砂岩那个编号的状态 -> 着色器里的编号；蘑菇块每一面看是盖着皮还是露着里面
static inline int cubeLook(int e, int f) {
  static const u8 LOOK[12] = { SANDSTONE, 17, 18, 19, 2, 4, 17, 18, 19, 20, 103, 17 };
  return e < 12 ? LOOK[e] : e >> f & 1 ? 24 : 20 + (e >> 6);
}
static int groupCount[12];   // 实心的 +X -X +Y -Y +Z -Z，再是镂空的六个朝向，各有几个面
int EXPORT(group_ptr)(void) { return (int)groupCount; }
// 返回一共几个面，顶点在 packed 里，同一组的挨在一起
SIMD int EXPORT(build_section)(int i) {
  static u8 groupOf[SEC * SEC * SEC * 6];
  dirty[i] = CLEAN;
  trace(i);
  __builtin_memset(groupCount, 0, sizeof groupCount);
  if (blockPage[i] == noLight || buried(i / NY, i % NY)) return 0;
  int s = i / NY, y0 = i % NY * SEC + MINY, x0 = slotX[s] * 16, z0 = slotZ[s] * 16, n = 0;
  float ox = (float)(((slotX[s] % PERIOD + PERIOD) % PERIOD) * 16), oz = (float)(((slotZ[s] % PERIOD + PERIOD) % PERIOD) * 16);
  gather(s, y0);
  for (int y = y0; y < y0 + SEC; y++) for (int z = z0; z < z0 + SEC; z++) for (int x = x0; x < x0 + SEC; x++) {
    int here[3] = { x, y, z }, b = nearB[spot(here)];
    if (!solid(b) || chest(b) || panel(b) || wide(b) || b == ICE) continue;   // 流体的网格在 JS 里生成
    int extra = b == SANDSTONE ? extPage[i][(y - y0) * 256 + (z - z0) * 16 + x - x0] : 0;
    int over[3] = { x, y + 1, z }, top = b == GRASS ? nearB[spot(over)] : 0, look = top == SNOW || top == SNOW_BLOCK ? SNOWY : b >= DSLAB && b < REPEATER ? (const u8[4]){ 4, 5, SANDSTONE, 2 }[b - DSLAB] : b;
    for (int f = 0; f < 6; f++) {
      if (extra) look = cubeLook(extra, f);
      int axis = f >> 1, dir = f & 1 ? -1 : 1, first = FIRST[f], second = 3 - axis - first;
      int front[3] = { x, y, z };
      front[axis] += dir;
      int facing = nearB[spot(front)];
      int inner = (low(b) && f == 2) || (b == SLAB_TOP && f == 3);   // 半砖在半格高处的那一面：总要画，亮度取自己这一格
      if (inner) front[1] = y;
      else {
        if (opaque(facing) || (f == 2 && low(facing)) || (f == 3 && facing == SLAB_TOP)) continue;
        if (halved(b) && f != 2 && f != 3 && facing == b) continue;
        if (farm(b) && f != 2 && f != 3 && farm(facing)) continue;
      }
      if (b == GLASS && facing == GLASS) continue;   // 相连的玻璃之间没有面
      if (!holes && leafy(b) && leafy(facing)) continue;   // 不透视时，树叶之间的面看不到
      u32 dim = shut(front);   // 正前方是树叶
      int l0 = cell(front), g0 = warm(front), bright = l0 > 2 || g0 > 2;
      u32 info[4];
      if (!smooth) for (int k = 0; k < 4; k++) info[k] = look | f << 8 | ((g0 * 4) & 31) << 11 | 3u << 16 | (u32)l0 * 4 << 18 | UV[k] | (u32)(g0 * 4 >> 5) << 27;   // 整面用正前方那格的亮度，没有遮蔽
      else for (int k = 0; k < 4; k++) {
        int d1 = FACES[f][k][first] ? 1 : -1, d2 = FACES[f][k][second] ? 1 : -1, p[3] = { front[0], front[1], front[2] };
        p[first] += d1; int l1 = cell(p), g1 = warm(p), s1 = shut(p); p[axis] += dir; int far1 = cell(p); p[axis] -= dir;
        p[second] += d2; int l3 = cell(p), g3 = warm(p), s3 = shut(p);
        p[first] -= d1; int l2 = cell(p), g2 = warm(p), s2 = shut(p); p[axis] += dir; int far2 = cell(p);
        if (far1 == SOLID && far2 == SOLID) { l3 = l1; g3 = g1; s3 = s1; }   // 看不到对角格时用第一边代替
        u32 open = !s1 + !s2 + !s3, sky = l0 + shine(l1, l0, bright) + shine(l2, l0, bright) + shine(l3, l0, bright);
        u32 fire = g0 + shine(g1, g0, bright) + shine(g2, g0, bright) + shine(g3, g0, bright);
        info[k] = look | f << 8 | (fire & 31) << 11 | open << 16 | sky << 18 | UV[k] | (fire >> 5) << 27 | dim << 28;
      }
      if (halved(b) && f != 2 && f != 3) for (int k = 0; k < 2; k++) {   // 半格高的侧面：中间那条边的亮度取上下两角的平均
        int up = 3 - k, to = b == SLAB ? up : k;
        u32 p = info[k], q = info[up];
        u32 fire = ((p >> 11 & 31) + (p >> 27 & 1) * 32 + (q >> 11 & 31) + (q >> 27 & 1) * 32 + 1) / 2, sky = ((p >> 18 & 63) + (q >> 18 & 63) + 1) / 2, open = ((p >> 16 & 3) + (q >> 16 & 3) + 1) / 2;
        info[to] = (info[to] & ~(31u << 11 | 1u << 27 | 63u << 18 | 3u << 16)) | (fire & 31) << 11 | (fire >> 5) << 27 | sky << 18 | open << 16;
      }
      int group = f + ((leafy(b) && holes) || b == GLASS || b == CAGE ? 6 : 0);
      groupOf[n >> 2] = group; groupCount[group]++;
      for (int i = 0; i < 4; i++) {
        const u8 *c = FACES[f][ORDER[i]];
        float high = farm(b) ? c[1] * 0.9375f : !halved(b) ? c[1] : b == SLAB ? c[1] * 0.5f : 0.5f + c[1] * 0.5f;
        mesh[n++] = (struct Vertex){ ox + (float)(x - x0 + c[0]), (float)y + high, oz + (float)(z - z0 + c[2]), info[ORDER[i]] };
      }
    }
  }
  int next[12], quads = n >> 2;
  for (int g = 0, at = 0; g < 12; g++) { next[g] = at; at += groupCount[g]; }
  for (int q = 0; q < quads; q++) {
    const v128_t *from = (const v128_t *)&mesh[q * 4]; v128_t *to = (v128_t *)&packed[next[groupOf[q]]++ * 4];
    to[0] = from[0]; to[1] = from[1]; to[2] = from[2]; to[3] = from[3];
  }
  return quads;
}
int EXPORT(section_count_ptr)(void) { return (int)openCells; }
int EXPORT(visibility_ptr)(void) { return (int)sight; }
int EXPORT(neighbor_ptr)(void) { return (int)links; }
