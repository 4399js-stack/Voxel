// 方块挖掘场的 WASM 模块：地形、动态区块、方块读写、天空光与方块光、区块段网格、射线检测
// 编译：zig cc -target wasm32-freestanding -O3 -mbulk-memory -nostdlib -Wl,--no-entry -Wl,-z,stack-size=16384 -o game.wasm game.c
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
// 80-95 立着的告示牌、96-99 墙上的告示牌（朝北南西东）：没有碰撞、不挡光，流体进不来
enum { GRASS = 1, BEDROCK = 6, SAPLING = 8, LEAVES = 15, WATER = 16, LAVA = 32, FLUID_END = 48, PLACED_LEAVES = 50, GLASS = 51,
       DANDELION = 70, POPPY = 71, RED_MUSHROOM = 72, BROWN_MUSHROOM = 73, SIGN = 80, WALL_SIGN = 96, SIGN_END = 100, SLAB = 105, SLAB_TOP = 106, SLAB_FULL = 107, TORCH = 110, TORCH_END = 115, FIRE = 120, DIAMOND_ORE = 109, CHEST = 130, CHEST_END = 142, FARM = 142, CROP = 150, CROP_END = 158, LIT_FURNACE = 162, FURNACE_END = 166 };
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
static u8 sight[SECTIONS][6], shown[SECTIONS];   // sight[段][进来的面]：能从哪些面出去；shown：从镜头那里看得到
static short table[TABLE * TABLE], links[SLOTS][4];   // links：东、西、南、北的相邻槽位，-1 = 没有载入
static int slotX[SLOTS], slotZ[SLOTS];
static double state[15];   // 0-2 位置, 3 竖直速度, 4 着地, 5 命中, 6-8 命中方块, 9-11 放置位置, 12-13 水平速度, 14 玩家身高
static struct Vertex { float x, y, z; u32 info; } mesh[SEC * SEC * SEC * 36];
static u8 area[80 * 80 * 160], fresh[CHUNK];   // 生成地形用的草稿；做好的一整个区块
static u32 queue[QUEUE], touched[TOUCHED], known[HASH];   // known：touched 里已有哪些格子（散列表，存编号 + 1）
static u8 level[QUEUE], before[TOUCHED];
static int head, tail, touchedCount, lit;

static inline int fluid(int b) { return b >= WATER && b < FLUID_END; }
static inline int hot(int b) { return b >= LAVA && b < FLUID_END; }
static inline int leafy(int b) { return b == LEAVES || b == PLACED_LEAVES; }
static inline int crop(int b) { return b >= CROP && b < CROP_END; }
static inline int farm(int b) { return b >= FARM && b < CROP; }
static inline int plant(int b) { return b == SAPLING || (b >= DANDELION && b <= BROWN_MUSHROOM) || crop(b); }
static inline int sign(int b) { return b >= SIGN && b < SIGN_END; }
static inline int torch(int b) { return b >= TORCH && b < TORCH_END; }
static inline int thin(int b) { return plant(b) || sign(b) || torch(b); }
static inline int chest(int b) { return b >= CHEST && b < CHEST_END; }
static inline int emits(int b) { return hot(b) || b == FIRE ? 15 : torch(b) ? 14 : b >= LIT_FURNACE && b < FURNACE_END ? 13 : b == BROWN_MUSHROOM; }   // 方块自己发的光
static inline int solid(int b) { return b && !thin(b) && !fluid(b) && b != FIRE; }          // 有碰撞
static inline int halved(int b) { return b == SLAB || b == SLAB_TOP; }            // 只占半格
static inline int low(int b) { return b == SLAB || farm(b); }                       // 底面是整面，顶面不到顶
static inline int opaque(int b) { return solid(b) && !leafy(b) && b != GLASS && !halved(b) && !farm(b) && !chest(b); }                  // 完全挡光
static inline int dims(int b) { return fluid(b) || leafy(b) || farm(b); }                     // 露天的光穿过时也要减 1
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
static inline int ticks(int b) { return b == GRASS || b == LEAVES || b == SAPLING || b == RED_MUSHROOM || b == BROWN_MUSHROOM || farm(b) || crop(b) || hot(b); }
static inline int inJs(int b) { return fluid(b) || plant(b) || torch(b); }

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
int EXPORT(light_ptr)(void) { return (int)skyPage; }
int EXPORT(glow_ptr)(void) { return (int)glowPage; }
int EXPORT(ticky_ptr)(void) { return (int)ticky; }
int EXPORT(loose_ptr)(void) { return (int)loose; }
int EXPORT(fresh_ptr)(void) { return (int)fresh; }
int EXPORT(dirty_chunk_ptr)(void) { return (int)dirtyChunk; }
int EXPORT(dirty_ptr)(void) { return (int)dirty; }
int EXPORT(mesh_ptr)(void) { return (int)mesh; }
int EXPORT(state_ptr)(void) { return (int)state; }
int EXPORT(table_ptr)(void) { return (int)table; }
int EXPORT(slot_x_ptr)(void) { return (int)slotX; }
int EXPORT(slot_z_ptr)(void) { return (int)slotZ; }
int EXPORT(area_ptr)(void) { return (int)area; }
int EXPORT(slot_limit)(void) { return SLOTS; }
void EXPORT(start)(void) {
  __builtin_memset(fullLight, 15, 4096); __builtin_memset(wall, SOLID, 4096);
  __builtin_memset(table, 255, sizeof table);
  for (int i = 0; i < SECTIONS; i++) { blockPage[i] = glowPage[i] = noLight; skyPage[i] = fullLight; }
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
  if (L == SKY) return i % CHUNK < CHUNK - 256 ? 0 : dims(blockOf(i)) ? 14 : 15;
  return emits(blockOf(i));
}
// 光从 a 往方向 k 走进 b 时，会不会被半砖贴着的那一整面挡住；上半格和下半格左右相邻时也拼成一整面
static inline int barred(int a, int b, int k) {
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
      int b = blockOf(j), v = L == SKY && k == DOWN && l == 15 && !dims(b) ? 15 : l - 1;
      if (v > 0 && lightOf(L, j) < v && !opaque(b) && !barred(from, b, k)) { setLight(L, j, v); push(j, v); }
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
    __builtin_memset(sight[sec], open ? 63 : 0, 6);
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
    freePage(blockPage[i]); freePage(skyPage[i]); freePage(glowPage[i]);
    blockPage[i] = glowPage[i] = noLight; skyPage[i] = fullLight;
    for (int L = 0; L < 3; L++) stamp(L, i);
    dirty[i] = CLEAN;
  }
  dirtyChunk[s] = 0;
}

// ---- 方块 ----
int EXPORT(get_block)(int x, int y, int z) { return block(x, y, z); }
void EXPORT(set_block)(int x, int y, int z, int b) {
  int i = at(x, y, z);
  if (i < 0) return;
  int old = blockOf(i), sec = i >> 12;
  if (old == (u8)b) return;
  put(blockPage, i, b);
  if (blockOf(i) != (u8)b) return;
  openCells[sec] += opaque(old) - opaque(b); ticky[sec] += ticks(b) - ticks(old); loose[sec] += inJs(b) - inJs(old);
  markBlock(x, y, z);
  if (!lit) return;
  // 不透明、半透光（流体和树叶）、空气之间变化才影响天空光；不透明或发的光有变化才影响方块光
  int was = opaque(old), now = opaque(b);
  int slab = halved(old) || halved(b) || farm(old) != farm(b);
  if (was != now || slab || dims(old) != dims(b)) updateLight(SKY, i);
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
  if (at(x, y, z) < 0 || solid(block(x, y, z)) || thin(block(x, y, z))) return 0;   // 流体会被方块顶掉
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
enum { LOW = MINY, HIGH = 80, DEEP = HIGH - LOW, SURF_SEA = 62 };   // 一个区块的底稿：-64 到 79 层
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
static int side, *draftX, *draftZ;
static struct Pool { int gx, gy, gz, ok, x, y, z, level, lava; } pools[4096];
static u32 heap(u32 bytes) {
  u32 old = __builtin_wasm_memory_grow(0, (bytes + 65535) / 65536);
  return old == (u32)-1 ? 0 : old * 65536;
}
// 换了视距：缓存至少要有 n x n 份。旧的还给页池。返回 1 表示内存搬过家
int EXPORT(cave_cache)(int n) {
  if (n <= side) return 0;
  u32 cells = (u32)n * n, p = heap(cells * 256 * DEEP + cells * 8);
  if (!p) return 0;
  if (drafts) for (u8 *q = drafts, *end = drafts + (u32)side * side * 256 * DEEP; q + 4096 <= end; q += 4096) freePage(q);
  side = n; drafts = (u8 *)p; draftX = (int *)(p + cells * 256 * DEEP); draftZ = draftX + cells;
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

// 地表高度，和地形版本 5 完全一样
static int surfaceTop(int x, int z) {
  u32 s = (u32)caveSeed * 2246822519u;
  float h = noise(x, z, 13.0f, s + 2246822519u) * 5.0f;
  h = noise(x, z, 34.0f, s) * 14.0f + h;
  h = noise(x, z, 6.0f, s + 198677742u) * 1.5f + h;
  return toInt(h) + 55;
}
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
  enum { ROWS = DEEP / 8 + 1 };
  static real grid[5][ROWS][5], thin[4][5][ROWS][5];   // 每 4x8x4 格算一次，中间插值（和原版一样）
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
    int x = cx * 16 + (k & 15), z = cz * 16 + (k >> 4), top = tops[k], soil = noise(x, z, 11.0f, s + 2445500261u) <= 0.74f, thick = 0;
    for (int y = top + 1; y <= SURF_SEA; y++) draft[(y - LOW) * 256 + k] = WATER;
    // 露出来的地面：离地表 8 格以内才有草皮，下面 3 层泥土；水下是泥土
    for (int y = top; soil && y >= top - 11; y--) {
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
  enum { N = 80, SPAN = 160, SKIN = 48 - LOW };
  __builtin_memset(area, 2, N * N * SKIN);
  __builtin_memset(area + N * N * DEEP, 0, N * N * (SPAN - DEEP));
  for (int c = 0; c < 5; c++) for (int a = 0; a < 5; a++) {
    const u8 *from = draftOf(cx + a - 2, cz + c - 2);
    for (int y = a == 0 || c == 0 || a == 4 || c == 4 ? SKIN : 0; y < DEEP; y++) for (int k = 0; k < 16; k++)
      __builtin_memcpy(area + (y * N + c * 16 + k) * N + a * 16, from + y * 256 + k * 16, 16);
  }
  // 水和熔岩旁边、下面空着的地方用石头堵上，免得悬着一面水墙
  static const int SIDE[5] = { 1, -1, N, -N, N * N };
  for (int y = 1; y <= SURF_SEA - LOW; y++) for (int k = 15; k < N - 15; k++) for (int x = 15; x < N - 15; x++) {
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
  { DIAMOND_ORE, 4, 70, -144, 16, 1, 50 }, { DIAMOND_ORE, 8, 20, -64, -4, 0, 50 }, { DIAMOND_ORE, 12, 1, -144, 16, 1, 70 }, { DIAMOND_ORE, 8, 40, -144, 16, 1, 100 } };   // 钻石只在地形版本 7（caves = 2）里有
// 区块 (cx, cz) 的矿脉写进草稿。草稿的最小角是 (x0, low, z0)，n x n 格，到 high - 1 层；top 以上没有石头，不用试
void EXPORT(veins)(int seed, int cx, int cz, int x0, int z0, int n, int low, int high, int top, int caves) {
  u32 own = (u32)cx * 0x4F9939F5u ^ (u32)cz * 0x1EF1565Bu ^ ((u32)seed ^ 0x66u) * 0x297A2D39u;
  own = (own ^ own >> 15) * 0x2C1B3C6Du; own ^= own >> 13;
  int layer = n * n;
  for (int v = 0; v < (int)(sizeof VEINS / sizeof *VEINS); v++) {
    if (VEINS[v].block == DIAMOND_ORE && caves < 2) continue;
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

// ---- 射线检测 ----
// 花按所在的 x、z 随机偏开最多 1/4 格（原版的算法）。返回 0-255：低 4 位是 x，高 4 位是 z，每份 1/30 格，7.5 是正中
int EXPORT(plant_shift)(int x, int z) {
  long long l = (long long)(int)((u32)x * 3129871u) ^ (long long)z * 116129781ll;
  l = (long long)((unsigned long long)l * (unsigned long long)l * 42317861ull + (unsigned long long)l * 11ull) >> 16;
  return (int)(l & 15) | (int)(l >> 8 & 15) << 4;
}
// 选取框（像素）：小麦每长一个阶段高 2，耕地高 15，树苗 12x12x12，花 6x10x6，蘑菇 6x6x6，立着的告示牌 8x16x8，墙上的告示牌 16x8x2。射线打中时返回 1，并给出打中的是哪一面
static int hitThin(int b, const double *o, const double *d, const int *c, double reach, int *normal) {
  int s = b == DANDELION || b == POPPY ? plant_shift(c[0], c[2]) : -1;
  double half = b == SAPLING ? 0.375 : 0.1875, tall = b == SAPLING ? 0.75 : s >= 0 ? 0.625 : 0.375;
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
    if (solid(b) && !halved(b) && !farm(b) && !chest(b)) {
      state[5] = 1;
      for (int a = 0; a < 3; a++) { state[6 + a] = (double)c[a]; state[9 + a] = (double)p[a]; }
      return;
    }
    int normal[3];
    if ((thin(b) || halved(b) || farm(b) || chest(b) || b == FIRE) && hitThin(b, o, d, c, reach, normal)) {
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
      if (solid(b) && b != GLASS) return t + -0.1;   // 镜头能穿过玻璃
    }
  }
  return most;
}

// ---- 区块段网格 ----
// 面的顺序 +X -X +Y -Y +Z -Z；每面四个角及其贴图角 UV = (0,1) (1,1) (1,0) (0,0)
static const u8 FACES[6][4][3] = {
  {{1,0,1},{1,0,0},{1,1,0},{1,1,1}}, {{0,0,0},{0,0,1},{0,1,1},{0,1,0}}, {{0,1,1},{1,1,1},{1,1,0},{0,1,0}},
  {{0,0,0},{1,0,0},{1,0,1},{0,0,1}}, {{0,0,1},{1,0,1},{1,1,1},{0,1,1}}, {{1,0,0},{0,0,0},{0,1,0},{1,1,0}} };
static const u8 FIRST[6] = { 1, 1, 0, 0, 0, 1 }, ORDER[6] = { 3, 0, 1, 3, 1, 2 };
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
static inline int shut(const int *p) { int b = nearB[spot(p)]; return solid(b) && b != GLASS && !halved(b) && !farm(b) && !chest(b); }   // 遮蔽：有完整碰撞的方块都算，包括树叶，玻璃除外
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
// ---- 遮挡剔除（原版 VisGraph）：一段里从哪面能看到哪面，由不挡光的格子连不连通决定 ----
static void trace(int i) {
  u8 *see = sight[i];
  __builtin_memset(see, openCells[i] ? 63 : 0, 6);
  if (!openCells[i] || openCells[i] > 4096 - 256) return;
  static u8 done[4096];
  static unsigned short stack[4096];
  const u8 *b = blockPage[i];
  for (int k = 0; k < 4096; k++) done[k] = opaque(b[k]);
  __builtin_memset(see, 0, 6);
  for (int from = 0; from < 4096; from++) {
    int edge = (from & 15) == 0 || (from & 15) == 15 || (from & 240) == 0 || (from & 240) == 240 || from < 256 || from >= 3840;
    if (!edge) { from |= 15; from--; continue; }   // 里面的格子跳到这一行的另一头
    if (done[from]) continue;
    int n = 0, faces = 0;
    stack[n++] = from; done[from] = 1;
    while (n) {
      int c = stack[--n], x = c & 15, z = c >> 4 & 15, y = c >> 8;
#define GO(ok, to, face) if (ok) { if (!done[to]) { done[to] = 1; stack[n++] = to; } } else faces |= 1 << face;
      GO(x < 15, c + 1, 0) GO(x > 0, c - 1, 1) GO(y > 0, c - 256, 2) GO(y < 15, c + 256, 3) GO(z < 15, c + 16, 4) GO(z > 0, c - 16, 5)
#undef GO
    }
    for (int f = 0; f < 6; f++) if (faces >> f & 1) see[f] |= faces;
  }
}
int EXPORT(shown_ptr)(void) { return (int)shown; }
// 从镜头所在的段出发，一段段往外看，不走回头的方向；走不到的段一定被挡住了。镜头在石头里或世界高度以外时不剔除
void EXPORT(look_from)(int x, int y, int z) {
  static int list[SECTIONS];
  static u8 came[SECTIONS], gone[SECTIONS];
  int cell = at(x, y, z);
  if (cell < 0 || opaque(blockOf(cell))) { __builtin_memset(shown, 1, sizeof shown); return; }
  __builtin_memset(shown, 0, sizeof shown);
  int head = 0, tail = 0;
  list[tail++] = cell >> 12; shown[cell >> 12] = 1; came[cell >> 12] = gone[cell >> 12] = 0;
  while (head < tail) {
    int i = list[head++], s = i / NY, k = i % NY;
    for (int d = 0; d < 6; d++) {
      if (gone[i] >> (d ^ 1) & 1) continue;
      if (came[i]) { int ok = 0; for (int f = 0; f < 6; f++) if (came[i] >> f & 1 && sight[i][f] >> d & 1) ok = 1; if (!ok) continue; }
      int j;
      if (d == 2) { if (!k) continue; j = i - 1; }
      else if (d == 3) { if (k == NY - 1) continue; j = i + 1; }
      else { int n = links[s][d < 2 ? d : d - 2]; if (n < 0) continue; j = n * NY + k; }
      if (shown[j]) { came[j] |= 1 << (d ^ 1); continue; }
      shown[j] = 1; came[j] = 1 << (d ^ 1); gone[j] = gone[i] | 1 << d;
      list[tail++] = j;
    }
  }
}
// i = 槽位 * 24 + 第几段
int EXPORT(build_section)(int i) {
  dirty[i] = CLEAN;
  trace(i);
  if (blockPage[i] == noLight || buried(i / NY, i % NY)) return 0;
  int s = i / NY, y0 = i % NY * SEC + MINY, x0 = slotX[s] * 16, z0 = slotZ[s] * 16, n = 0;
  float ox = (float)(((slotX[s] % PERIOD + PERIOD) % PERIOD) * 16), oz = (float)(((slotZ[s] % PERIOD + PERIOD) % PERIOD) * 16);
  gather(s, y0);
  for (int y = y0; y < y0 + SEC; y++) for (int z = z0; z < z0 + SEC; z++) for (int x = x0; x < x0 + SEC; x++) {
    int here[3] = { x, y, z }, b = nearB[spot(here)];
    if (!solid(b) || chest(b)) continue;   // 流体的网格在 JS 里生成
    for (int f = 0; f < 6; f++) {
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
      if (!smooth) for (int k = 0; k < 4; k++) info[k] = b | f << 8 | ((g0 * 4) & 31) << 11 | 3u << 16 | (u32)l0 * 4 << 18 | UV[k] | (u32)(g0 * 4 >> 5) << 27;   // 整面用正前方那格的亮度，没有遮蔽
      else for (int k = 0; k < 4; k++) {
        int d1 = FACES[f][k][first] ? 1 : -1, d2 = FACES[f][k][second] ? 1 : -1, p[3] = { front[0], front[1], front[2] };
        p[first] += d1; int l1 = cell(p), g1 = warm(p), s1 = shut(p); p[axis] += dir; int far1 = cell(p); p[axis] -= dir;
        p[second] += d2; int l3 = cell(p), g3 = warm(p), s3 = shut(p);
        p[first] -= d1; int l2 = cell(p), g2 = warm(p), s2 = shut(p); p[axis] += dir; int far2 = cell(p);
        if (far1 == SOLID && far2 == SOLID) { l3 = l1; g3 = g1; s3 = s1; }   // 看不到对角格时用第一边代替
        u32 open = !s1 + !s2 + !s3, sky = l0 + shine(l1, l0, bright) + shine(l2, l0, bright) + shine(l3, l0, bright);
        u32 fire = g0 + shine(g1, g0, bright) + shine(g2, g0, bright) + shine(g3, g0, bright);
        info[k] = b | f << 8 | (fire & 31) << 11 | open << 16 | sky << 18 | UV[k] | (fire >> 5) << 27 | dim << 28;
      }
      if (halved(b) && f != 2 && f != 3) for (int k = 0; k < 2; k++) {   // 半格高的侧面：中间那条边的亮度取上下两角的平均
        int up = 3 - k, to = b == SLAB ? up : k;
        u32 p = info[k], q = info[up];
        u32 fire = ((p >> 11 & 31) + (p >> 27 & 1) * 32 + (q >> 11 & 31) + (q >> 27 & 1) * 32 + 1) / 2, sky = ((p >> 18 & 63) + (q >> 18 & 63) + 1) / 2, open = ((p >> 16 & 3) + (q >> 16 & 3) + 1) / 2;
        info[to] = (info[to] & ~(31u << 11 | 1u << 27 | 63u << 18 | 3u << 16)) | (fire & 31) << 11 | (fire >> 5) << 27 | sky << 18 | open << 16;
      }
      for (int i = 0; i < 6; i++) {
        const u8 *c = FACES[f][ORDER[i]];
        float high = farm(b) ? c[1] * 0.9375f : !halved(b) ? c[1] : b == SLAB ? c[1] * 0.5f : 0.5f + c[1] * 0.5f;
        mesh[n++] = (struct Vertex){ ox + (float)(x - x0 + c[0]), (float)y + high, oz + (float)(z - z0 + c[2]), info[ORDER[i]] };
      }
    }
  }
  return n;
}
int EXPORT(section_count_ptr)(void) { return (int)openCells; }
int EXPORT(visibility_ptr)(void) { return (int)sight; }
int EXPORT(neighbor_ptr)(void) { return (int)links; }
