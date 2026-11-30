import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.Random;

import ru.di9.minecraft.shared.biome.BiomeGenBase;
import ru.di9.minecraft.shared.chunk.ChunkProviderGenerate;
import ru.di9.minecraft.shared.chunk.Chunk;
import ru.di9.minecraft.shared.chunk.IChunkProvider;
import ru.di9.minecraft.shared.genlayer.GenLayer;
import ru.di9.minecraft.shared.noise.NoiseGeneratorOctaves;
import ru.di9.minecraft.shared.map.MapGenBase;
import ru.di9.minecraft.shared.world.World;
import ru.di9.minecraft.shared.world.WorldType;
import ru.di9.minecraft.shared.world.WorldInfo;
import ru.di9.minecraft.shared.world.WorldProvider;
import ru.di9.minecraft.shared.world.WorldSettings;

/**
 * Golden-vector emitter backed by the historical Release 1.2.5 Java classes.
 * This file is intentionally not part of the normal C++ build. See
 * tools/regenerate-goldens.ps1.
 */
public final class R125Oracle {
    private static Object unsafe;

    private static Object unsafe() throws Exception {
        if (unsafe == null) {
            Field uf = Class.forName("sun.misc.Unsafe").getDeclaredField("theUnsafe");
            uf.setAccessible(true);
            unsafe = uf.get(null);
        }
        return unsafe;
    }

    private static Object allocate(Class<?> type) throws Exception {
        Method m = unsafe().getClass().getMethod("allocateInstance", Class.class);
        return m.invoke(unsafe(), type);
    }

    private static long fnv(long h, long v) {
        for (int i = 0; i < 8; ++i) {
            h ^= (v >>> (i * 8)) & 0xffL;
            h *= 0x100000001b3L;
        }
        return h;
    }

    private static long hashInts(int[] values) {
        long h = 0xcbf29ce484222325L;
        for (int v : values) h = fnv(h, v & 0xffffffffL);
        return h;
    }

    private static long hashInts(int[] values, int count) {
        long h = 0xcbf29ce484222325L;
        for (int i = 0; i < count; ++i) h = fnv(h, values[i] & 0xffffffffL);
        return h;
    }

    private static long hashDoubles(double[] values) {
        long h = 0xcbf29ce484222325L;
        for (double v : values) h = fnv(h, Double.doubleToRawLongBits(v));
        return h;
    }

    private static void set(Object o, String name, Object value) throws Exception {
        Class<?> type = o.getClass();
        Field f = null;
        while (type != null && f == null) {
            try { f = type.getDeclaredField(name); }
            catch (NoSuchFieldException ignored) { type = type.getSuperclass(); }
        }
        if (f == null) throw new NoSuchFieldException(name);
        f.setAccessible(true);
        f.set(o, value);
    }

    private static Object get(Object o, String name) throws Exception {
        Class<?> type = o.getClass();
        Field f = null;
        while (type != null && f == null) {
            try { f = type.getDeclaredField(name); }
            catch (NoSuchFieldException ignored) { type = type.getSuperclass(); }
        }
        if (f == null) throw new NoSuchFieldException(name);
        f.setAccessible(true);
        return f.get(o);
    }

    private static ChunkProviderGenerate bareProvider(long seed) throws Exception {
        ChunkProviderGenerate p = (ChunkProviderGenerate) allocate(ChunkProviderGenerate.class);

        Random random = new Random(seed);
        set(p, "noiseGen1", new NoiseGeneratorOctaves(random, 16));
        set(p, "noiseGen2", new NoiseGeneratorOctaves(random, 16));
        set(p, "noiseGen3", new NoiseGeneratorOctaves(random, 8));
        set(p, "noiseGen4", new NoiseGeneratorOctaves(random, 4));
        set(p, "noiseGen5", new NoiseGeneratorOctaves(random, 10));
        set(p, "noiseGen6", new NoiseGeneratorOctaves(random, 16));
        set(p, "mobSpawnerNoise", new NoiseGeneratorOctaves(random, 8));
        return p;
    }

    private static World oracleWorld(long seed) throws Exception {
        World world = (World) allocate(World.class);
        WorldInfo info = new WorldInfo(new WorldSettings(seed, 0, false, false, WorldType.DEFAULT), "oracle");
        WorldProvider provider = WorldProvider.getProviderForDimension(0);
        set(world, "worldInfo", info);
        set(world, "worldProvider", provider);
        IChunkProvider empty = (IChunkProvider) Proxy.newProxyInstance(
                R125Oracle.class.getClassLoader(), new Class<?>[]{IChunkProvider.class},
                (proxy, method, args) -> {
                    Class<?> r = method.getReturnType();
                    if (r == boolean.class) return false;
                    if (r == int.class) return 0;
                    if (r == long.class) return 0L;
                    return null;
                });
        set(world, "chunkProvider", empty);
        set(world, "worldAccesses", new ArrayList<>());
        provider.registerWorld(world);
        return world;
    }

    private static byte[] fullChunk(long seed, int cx, int cz) throws Exception {
        World world = oracleWorld(seed);
        Chunk chunk = new ChunkProviderGenerate(world, seed, false).provideChunk(cx, cz);
        byte[] out = new byte[16 * 16 * 128];
        int at = 0;
        for (int x = 0; x < 16; ++x)
            for (int z = 0; z < 16; ++z)
                for (int y = 0; y < 128; ++y)
                    out[at++] = (byte) chunk.getBlockID(x, y, z);
        return out;
    }

    private static long[] chunkStages(long seed, int cx, int cz) throws Exception {
        World world = oracleWorld(seed);
        ChunkProviderGenerate p = new ChunkProviderGenerate(world, seed, false);
        ((Random) get(p, "rand")).setSeed((long) cx * 0x4f9939f508L + (long) cz * 0x1ef1565bd5L);
        byte[] blocks = new byte[16 * 16 * 128];
        p.generateTerrain(cx, cz, blocks);
        long base = hashBytes(blocks);
        BiomeGenBase[] biomes = world.getWorldChunkManager().loadBlockGeneratorData(
                null, cx * 16, cz * 16, 16, 16);
        p.replaceBlocksForBiome(cx, cz, blocks, biomes);
        long surface = hashBytes(blocks);
        ((MapGenBase) get(p, "caveGenerator")).generate(p, world, cx, cz, blocks);
        long caves = hashBytes(blocks);
        ((MapGenBase) get(p, "ravineGenerator")).generate(p, world, cx, cz, blocks);
        return new long[]{base, surface, caves, hashBytes(blocks)};
    }

    private static long hashBytes(byte[] values) {
        long h = 0xcbf29ce484222325L;
        for (byte v : values) {
            h ^= v & 0xffL;
            h *= 0x100000001b3L;
        }
        return h;
    }

    private static double[] density(long seed, int cx, int cz) throws Exception {
        ChunkProviderGenerate p = bareProvider(seed);
        int[] ids = GenLayer.func_00310(seed, WorldType.DEFAULT)[0].getInts(
                cx * 4 - 2, cz * 4 - 2, 10, 10);
        BiomeGenBase[] biomes = new BiomeGenBase[ids.length];
        for (int i = 0; i < ids.length; ++i) biomes[i] = BiomeGenBase.biomeList[ids[i]];
        set(p, "biomesForGeneration", biomes);
        Method m = ChunkProviderGenerate.class.getDeclaredMethod(
                "initializeNoiseField", double[].class,
                int.class, int.class, int.class, int.class, int.class, int.class);
        m.setAccessible(true);
        return (double[]) m.invoke(p, null, cx * 4, 0, cz * 4, 5, 17, 5);
    }

    private static void emitRng() {
        long[] seeds = {0L, 1L, -1L, 0x123456789abcdef0L};
        for (long seed : seeds) {
            Random r = new Random(seed);
            System.out.printf("RNG %d", seed);
            for (int i = 0; i < 5; ++i) System.out.printf(" %d", r.nextInt(1000000007));
            for (int i = 0; i < 3; ++i)
                System.out.printf(" %016x", Double.doubleToRawLongBits(r.nextDouble()));
            System.out.println();
            Random lr = new Random(seed);
            System.out.printf("LONG %d %d %d%n", seed, lr.nextLong(), lr.nextLong());
        }
    }

    private static void emitNoise() {
        long[] seeds = {0L, 1L, -1234567890123456789L};
        for (long seed : seeds) {
            NoiseGeneratorOctaves n2 = new NoiseGeneratorOctaves(new Random(seed), 16);
            double[] a = n2.generateNoiseOctaves(null, -37, 91, 5, 5, 200.0, 200.0, 0.5);
            NoiseGeneratorOctaves n3 = new NoiseGeneratorOctaves(new Random(seed), 8);
            double[] b = n3.generateNoiseOctaves(null, -8, 0, 12, 5, 17, 5,
                    684.412 / 80.0, 684.412 / 160.0, 684.412 / 80.0);
            System.out.printf("NOISE %d %016x %016x %016x %016x %016x %016x%n",
                    seed, hashDoubles(a), hashDoubles(b),
                    Double.doubleToRawLongBits(a[0]), Double.doubleToRawLongBits(a[24]),
                    Double.doubleToRawLongBits(b[0]), Double.doubleToRawLongBits(b[424]));
        }
    }

    private static void emitBiome() {
        long[] seeds = {0L, 1L, -1L, 1234567890123456789L};
        int[][] positions = {{0, 0}, {-123, 456}, {100000, -100000}};
        for (long seed : seeds) {
            GenLayer[] layers = GenLayer.func_00310(seed, WorldType.DEFAULT);
            for (int[] pos : positions) {
                int[] generation = layers[0].getInts(pos[0], pos[1], 10, 10);
                long generationHash = hashInts(generation, 100);
                int generationCenter = generation[55];
                int[] blocks = layers[1].getInts(pos[0] * 4, pos[1] * 4, 16, 16);
                System.out.printf("BIOME %d %d %d %016x %016x %d %d%n", seed,
                        pos[0], pos[1], generationHash, hashInts(blocks),
                        generationCenter, blocks[136]);
            }
        }
    }

    private static void emitDensity() throws Exception {
        long[] seeds = {0L, 1L, -1L, 1234567890123456789L};
        int[][] chunks = {{0, 0}, {-3, 7}, {6250, -6250}};
        int[] samples = {0, 8, 16, 17, 144, 212, 280, 416, 424};
        for (long seed : seeds) for (int[] c : chunks) {
            double[] d = density(seed, c[0], c[1]);
            System.out.printf("DENSITY %d %d %d %016x", seed, c[0], c[1], hashDoubles(d));
            for (int i : samples) System.out.printf(" %016x", Double.doubleToRawLongBits(d[i]));
            System.out.println();
        }
    }

    private static void emitChunks() throws Exception {
        long[] seeds = {0L, 1L, -1L, 1234567890123456789L};
        int[][] chunks = {{0, 0}, {-3, 7}, {12, -9}};
        for (long seed : seeds) for (int[] c : chunks) {
            byte[] blocks = fullChunk(seed, c[0], c[1]);
            long[] stages = chunkStages(seed, c[0], c[1]);
            int solid = 0, air = 0;
            for (byte b : blocks) { if (b == 0) ++air; else ++solid; }
            System.out.printf("CHUNK %d %d %d %016x %d %d", seed, c[0], c[1],
                    hashBytes(blocks), solid, air);
            int[] sample = {0, 1, 62, 63, 64, 127, 16384, 32767};
            for (int i : sample) System.out.printf(" %d", blocks[i] & 0xff);
            System.out.println();
            System.out.printf("STAGES %d %d %d %016x %016x %016x %016x%n",
                    seed, c[0], c[1], stages[0], stages[1], stages[2], stages[3]);
        }
    }

    private static void findRavines() throws Exception {
        int found = 0;
        for (long seed = 0; seed < 32 && found < 4; ++seed) {
            for (int cx = -8; cx <= 8 && found < 4; ++cx) for (int cz = -8; cz <= 8 && found < 4; ++cz) {
                long[] s = chunkStages(seed, cx, cz);
                if (s[2] != s[3]) {
                    System.out.printf("RAVINE %d %d %d %016x %016x%n", seed, cx, cz, s[2], s[3]);
                    ++found;
                }
            }
        }
    }

    private static void emitCandidateChunks() throws Exception {
        long[] seeds = {58L, 194L};
        int[][] centers = {{-1, 1}, {0, 0}};
        for (int i = 0; i < seeds.length; ++i)
            for (int dx = -1; dx <= 1; ++dx) for (int dz = -1; dz <= 1; ++dz) {
                int cx = centers[i][0] + dx, cz = centers[i][1] + dz;
                System.out.printf("CANDIDATE %d %d %d %016x%n", seeds[i], cx, cz,
                        hashBytes(fullChunk(seeds[i], cx, cz)));
            }
    }

    public static void main(String[] args) throws Exception {
        if (args.length == 3) {
            long seed = Long.parseLong(args[0]);
            int cx = Integer.parseInt(args[1]), cz = Integer.parseInt(args[2]);
            byte[] blocks = fullChunk(seed, cx, cz);
            System.out.printf("CHUNK %d %d %d %016x%n", seed, cx, cz, hashBytes(blocks));
            return;
        }
        emitRng();
        emitNoise();
        emitBiome();
        emitDensity();
        emitChunks();
        findRavines();
        emitCandidateChunks();
    }
}
