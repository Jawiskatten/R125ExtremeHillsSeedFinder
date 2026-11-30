#define R125_NO_MAIN
#include "../r125_island_finder.cpp"

#include <cstring>
#include <sstream>

namespace {
int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) { std::cerr << "FAIL: " << what << '\n'; ++failures; }
}

std::uint64_t bits(double v) {
    std::uint64_t out;
    std::memcpy(&out, &v, sizeof(out));
    return out;
}

std::uint64_t fnvWord(std::uint64_t h, std::uint64_t v) {
    for (int i=0;i<8;++i) { h^=(v>>(i*8))&0xffU; h*=0x100000001b3ULL; }
    return h;
}

std::uint64_t hashBytes(const std::array<std::uint8_t,r125::CHUNK*r125::CHUNK*r125::HEIGHT>& values) {
    std::uint64_t h=0xcbf29ce484222325ULL;
    for(auto v:values) { h^=v; h*=0x100000001b3ULL; }
    return h;
}

template<class T, class F> std::uint64_t hashValues(const T& values,F convert) {
    std::uint64_t h=0xcbf29ce484222325ULL;
    for(auto v:values) h=fnvWord(h,convert(v));
    return h;
}

void testRng() {
    struct V { std::uint64_t seed; int ints[5]; std::uint64_t doubles[3]; };
    const V vectors[] = {
        {0ULL,{569741353,785505941,516548029,302116440,368843508},{0x3fd3c77c08ce970aULL,0x3fbdf425263e2e88ULL,0x3fe90254eaaa6e69ULL}},
        {1ULL,{569548978,215764588,880641847,874970313,446064254},{0x3fa28d71aa9678f0ULL,0x3fe51570bfbdf6ceULL,0x3fe6be61080c872bULL}},
        {~0ULL,{577549913,943952225,26349579,176895432,421815597},{0x3fe339b76b54dd9cULL,0x3fd98df14d37f9bcULL,0x3facf271e72c3a80ULL}},
        {0x123456789abcdef0ULL,{40484832,325594389,339463097,151960587,712771187},{0x3fe055c303d64ad7ULL,0x3fea06f2fcde39ceULL,0x3fd1c05b0cd29ab2ULL}},
    };
    for(const auto& v:vectors) {
        r125::JavaRandom r(v.seed);
        for(int i=0;i<5;++i) check(r.nextInt(1000000007)==v.ints[i],"java.util.Random nextInt");
        for(int i=0;i<3;++i) check(bits(r.nextDouble())==v.doubles[i],"java.util.Random nextDouble");
    }
    struct L { std::uint64_t seed; std::int64_t a,b; };
    const L longs[]={
        {0ULL,-4962768465676381896LL,4437113781045784766LL},
        {1ULL,-4964420948893066024LL,7564655870752979346LL},
        {~0ULL,4961115982468162243LL,226341162490527646LL},
        {0x123456789abcdef0ULL,347762063794264619LL,-6940843621648336874LL},
    };
    for(auto v:longs) { r125::JavaRandom r(v.seed); check(r.nextLong()==v.a&&r.nextLong()==v.b,"java.util.Random nextLong"); }
}

void testNoise() {
    struct V { std::uint64_t seed,h2,h3,a0,a24,b0,b424; };
    const V vectors[] = {
        {0ULL,0xd0e7845a95cc7cf7ULL,0x4deaeb21abafc345ULL,0xc0aa18a45d087c3eULL,0xc0af85a170328a62ULL,0xbfd73849cc4aed40ULL,0x405126eb89cc9674ULL},
        {1ULL,0xe8ba59e5244e4cefULL,0x16ac3eaf77181da9ULL,0x40ca1a7567660494ULL,0x40c64f5ea361e898ULL,0x40465a1372d65f9cULL,0x4060b05f38be22e2ULL},
        {static_cast<std::uint64_t>(-1234567890123456789LL),0x6e734a2f795a19ffULL,0xae2fbc6338b2fefaULL,0xc0a16143b90fe7a2ULL,0xc0a67439c87faa4cULL,0xc04e7290f5de0594ULL,0xc03950d90f10933eULL},
    };
    for(const auto& v:vectors) {
        r125::JavaRandom r2(v.seed); r125::Octaves n2(r2,16);
        auto a=n2.generate2(-37,91,5,5,200.0,200.0);
        r125::JavaRandom r3(v.seed); r125::Octaves n3(r3,8);
        auto b=n3.generate3(-8,0,12,5,17,5,684.412/80.0,684.412/160.0,684.412/80.0);
        if(hashValues(b,[](double x){return bits(x);})!=v.h3) {
            std::cerr<<std::hex<<"3D actual hash="<<hashValues(b,[](double x){return bits(x);})
                     <<" first="<<bits(b[0])<<" last="<<bits(b[424])<<std::dec<<'\n';
        }
        check(hashValues(a,[](double x){return bits(x);})==v.h2,"legacy 2D octave hash");
        check(hashValues(b,[](double x){return bits(x);})==v.h3,"3D octave hash");
        check(bits(a[0])==v.a0 && bits(a[24])==v.a24,"legacy 2D samples");
        check(bits(b[0])==v.b0 && bits(b[424])==v.b424,"3D samples");
    }
}

void testBiomes() {
    struct V { std::uint64_t seed; int x,z; std::uint64_t gen,block; int gc,bc; };
    const V vectors[] = {
        {0ULL,0,0,0x14d5bceae7b5b1a5ULL,0x28c31cf8df2ec325ULL,0,0},
        {1ULL,0,0,0x1f842ed4affbc625ULL,0x93789028c9b8e325ULL,2,2},
        {1ULL,-123,456,0xff78d917572988a5ULL,0x535836990a1a8325ULL,4,4},
        {~0ULL,0,0,0xf4da1804b6d15aa2ULL,0x45f8fcdaa62c4d42ULL,7,0},
        {1234567890123456789ULL,-123,456,0x5093eb738eda3224ULL,0x9469b8fe1a19bea4ULL,13,13},
        {1234567890123456789ULL,100000,-100000,0xa01aaedc6a2ab785ULL,0x09d35a4c49f5a632ULL,16,7},
    };
    for(const auto& v:vectors) {
        Generator g; setupGenerator(&g,MC_1_2_5,0); applySeed(&g,DIM_OVERWORLD,v.seed);
        Range gr{4,v.x,v.z,10,10,0,1};
        int* gp=allocCache(&g,gr); check(gp && genBiomes(&g,gp,gr)==0,"generation biome call");
        std::array<int,100> ga{}; if(gp) {std::copy(gp,gp+100,ga.begin());std::free(gp);}
        Range br{1,v.x*4,v.z*4,16,16,0,1}; int* bp=allocCache(&g,br);
        check(bp && genBiomes(&g,bp,br)==0,"block biome call");
        std::array<int,256> ba{}; if(bp) {std::copy(bp,bp+256,ba.begin());std::free(bp);}
        auto ih=[](int x){return static_cast<std::uint64_t>(static_cast<std::uint32_t>(x));};
        if(hashValues(ga,ih)!=v.gen) std::cerr<<std::hex<<"biome gen actual="<<hashValues(ga,ih)<<std::dec<<" center="<<ga[55]<<'\n';
        check(hashValues(ga,ih)==v.gen && ga[55]==v.gc,"R1.2.5 generation biomes");
        check(hashValues(ba,ih)==v.block && ba[136]==v.bc,"R1.2.5 block biomes");
    }
}

void testEdgeBiomeFilter() {
    Generator g;setupGenerator(&g,MC_1_2_5,0);applySeed(&g,DIM_OVERWORLD,2);
    constexpr int cx=-8,cz=1;
    check(getBiomeAt(&g,1,cx*16+8,0,cz*16+8)==r125::HILLS_EDGE,"edge-only fixture center is not Extreme Hills");
    check(getBiomeAt(&g,1,cx*16,0,cz*16+1)==r125::HILLS,"edge-only fixture contains Extreme Hills at chunk edge");
    bool pointwise=false;
    for(int x=0;x<16;++x)for(int z=0;z<16;++z)
        pointwise=pointwise||getBiomeAt(&g,1,cx*16+x,0,cz*16+z)==r125::HILLS;
    check(pointwise&&r125::chunkContainsExtremeHills(g,cx,cz),"bulk cubiomes filter agrees with pointwise edge-only query");

    applySeed(&g,DIM_OVERWORLD,0);bool emptyPointwise=false;
    for(int x=0;x<16;++x)for(int z=0;z<16;++z)
        emptyPointwise=emptyPointwise||getBiomeAt(&g,1,x,0,z)==r125::HILLS;
    check(r125::chunkContainsExtremeHills(g,0,0)==emptyPointwise,"bulk cubiomes filter agrees for non-edge fixture");

    applySeed(&g,DIM_OVERWORLD,2);auto scan=r125::scanExtremeHills(g,8);auto& batched=scan.chunks;
    std::set<std::pair<int,int>> batchSet(batched.begin(),batched.end());
    check(batchSet.count({cx,cz})==1,"batched filter retains edge-only Extreme Hills chunk");
    for(int x=-2;x<=2;++x)for(int z=-2;z<=2;++z)
        check(batchSet.count({x,z})==static_cast<std::size_t>(r125::chunkContainsExtremeHills(g,x,z)),"batched Extreme Hills grid matches per-chunk cubiomes filter");
    check(scan.features.ehChunks==batched.size(),"biome feature chunk count matches filter output");
    check(scan.features.ehCells>=scan.features.maxCellComponent&&scan.features.maxCellComponent>0,"biome cell component is bounded and nonempty");
    check(scan.features.maxChunkComponent<=scan.features.ehChunks&&scan.features.maxChunkComponent>0,"biome chunk component is bounded and nonempty");
    check(scan.features.boundaryEdges==scan.features.neighborOcean+scan.features.neighborPlains+scan.features.neighborDesert+
          scan.features.neighborForest+scan.features.neighborTaiga+scan.features.neighborRiver+scan.features.neighborEdge+
          scan.features.neighborOther,"biome boundary neighbors include the exact one-block halo");

    r125::SmartFilterConfig permissive{1,1,1,1};
    check(r125::passesSmartFilter(scan.features,permissive),"permissive smart filter accepts an EH region");
    auto impossible=permissive;impossible.minCells=scan.features.ehCells+1;
    check(!r125::passesSmartFilter(scan.features,impossible),"smart filter rejects a failed threshold");
}

void testDensity() {
    struct V { std::uint64_t seed; int cx,cz; std::uint64_t sample[9]; };
    const V vectors[] = {
        {0ULL,0,0,{0x408396870cb30bc6ULL,0xc0426f2683610d0eULL,0xc024000000000000ULL,0x4083897b45bf6d3dULL,0xc042e503393e7920ULL,0xc04217a7b06ea047ULL,0xc0404587ae96d7dcULL,0xc03efa9e4621ee06ULL,0xc024000000000000ULL}},
        {1ULL,0,0,{0x4095761266b82d25ULL,0xbfd0d2099dede840ULL,0xc024000000000000ULL,0x40956b72ce348201ULL,0xbfe1f0b64e7fb0c0ULL,0x401251fca1fefd28ULL,0x400946211a3619b0ULL,0x402f02d93deef2eaULL,0xc024000000000000ULL}},
        {~0ULL,-3,7,{0x40847344a93cc0b5ULL,0xc052feb9f4975376ULL,0xc024000000000000ULL,0x40835d33445c4581ULL,0xc05149747c78481fULL,0xc051e1a93c7904a8ULL,0xc05684d62ff606acULL,0xc05f0bc5cc544b04ULL,0xc024000000000000ULL}},
        {1234567890123456789ULL,6250,-6250,{0x40835b3ba25bec20ULL,0xc0503247bb3f537eULL,0xc024000000000000ULL,0x4083721580672584ULL,0xc04bb964e818afe6ULL,0xc04c6f415554c410ULL,0xc04b486af7f4e669ULL,0xc0468a4920598dcfULL,0xc024000000000000ULL}},
    };
    const int at[]={0,8,16,17,144,212,280,416,424};
    for(const auto& v:vectors) {
        Generator g; setupGenerator(&g,MC_1_2_5,0); applySeed(&g,DIM_OVERWORLD,v.seed);
        auto d=r125::Terrain(v.seed).generateDensity(g,v.cx,v.cz);
        for(int i=0;i<9;++i) {
            const double expected=[](std::uint64_t u){double x;std::memcpy(&x,&u,8);return x;}(v.sample[i]);
            const double tolerance=std::max(1.0,std::abs(expected))*2e-13;
            if(std::abs(d[at[i]]-expected)>tolerance)
                std::cerr<<"density seed="<<static_cast<std::int64_t>(v.seed)<<" chunk="<<v.cx<<","<<v.cz<<" at="<<at[i]<<" actual="<<std::hex<<bits(d[at[i]])<<" expected="<<v.sample[i]<<std::dec<<'\n';
            check(std::abs(d[at[i]]-expected)<=tolerance,"R1.2.5 terrain density sample");
        }
    }
    // Although adjacent chunks address the same mathematical boundary, the
    // Java generator derives each chunk's floating octave origin separately.
    // Re-batching those columns changes operation order and is not exact.
    Generator g;setupGenerator(&g,MC_1_2_5,0);applySeed(&g,DIM_OVERWORLD,2);r125::Terrain terrain(2);
    const auto left=terrain.generateDensity(g,-3,7),right=terrain.generateDensity(g,-2,7);std::size_t boundaryDifferences=0;
    for(int z=0;z<5;++z)for(int y=0;y<17;++y)boundaryDifferences+=bits(left[((4*5)+z)*17+y])!=bits(right[z*17+y]);
    check(boundaryDifferences>0,"vanilla per-chunk density boundaries are not safely shareable bit-for-bit");
}

void testChunkStages() {
    struct V { std::uint64_t seed; int cx,cz; std::uint64_t base,surface; };
    const V vectors[]={
        {0ULL,0,0,0xbc4c8f0f14ce7d6dULL,0xebf6a6f5b8bd9205ULL},
        {0ULL,-3,7,0xf6054158206e463dULL,0x9732286d2533ff0dULL},
        {1ULL,0,0,0x44329633919ffa94ULL,0x8d6f8a2b19ebe7d1ULL},
        {~0ULL,-3,7,0xea0911274c46e17dULL,0x76a91e051d4d134bULL},
        {1234567890123456789ULL,12,-9,0x1edd254225daa03aULL,0xc5bff01afe1a2cf7ULL},
    };
    for(const auto& v:vectors) {
        Generator g; setupGenerator(&g,MC_1_2_5,0); applySeed(&g,DIM_OVERWORLD,v.seed);
        r125::Terrain t(v.seed);
        check(hashBytes(t.generate(g,v.cx,v.cz))==v.base,"full base-terrain block hash");
        auto surface=t.generateSurface(g,v.cx,v.cz); auto sh=hashBytes(surface);
        if(sh!=v.surface) std::cerr<<"surface seed="<<static_cast<std::int64_t>(v.seed)<<" chunk="<<v.cx<<","<<v.cz<<" actual="<<std::hex<<sh<<" expected="<<v.surface<<std::dec<<'\n';
        check(sh==v.surface,"surface/bedrock block hash");
    }

    struct C { std::uint64_t seed; int cx,cz; std::uint64_t caves; };
    const C carved[]={
        {0ULL,0,0,0x63441b9652a943ceULL},
        {0ULL,12,-9,0xb2cd1353964bbf36ULL},
        {1ULL,0,0,0x95d22bfea1c401f1ULL},
        {~0ULL,-3,7,0x3fbe6f0bf08a46cfULL},
        {1234567890123456789ULL,12,-9,0x7605ea6c36f25348ULL},
    };
    for(const auto& v:carved) {
        Generator g; setupGenerator(&g,MC_1_2_5,0); applySeed(&g,DIM_OVERWORLD,v.seed);
        auto blocks=r125::Terrain(v.seed).generateSurface(g,v.cx,v.cz);
        r125::CaveCarver().generate(g,v.seed,v.cx,v.cz,blocks);
        auto h=hashBytes(blocks);
        if(h!=v.caves) std::cerr<<"caves seed="<<static_cast<std::int64_t>(v.seed)<<" chunk="<<v.cx<<","<<v.cz<<" actual="<<std::hex<<h<<" expected="<<v.caves<<std::dec<<'\n';
        check(h==v.caves,"cave-carved block hash");
    }
    struct R { int cx,cz; std::uint64_t caves,full; };
    const R ravines[]={
        {-8,3,0x0c57737e5bdae81fULL,0x001261bb030dcf26ULL},
        {-8,8,0xeda8394f70b59969ULL,0x0558b65eca913d92ULL},
        {-7,3,0xd8b150dcbd718a4dULL,0x874607c47bc5da45ULL},
        {-6,3,0xcda374374003d733ULL,0x72c62d2330e7d5dbULL},
    };
    for(const auto& v:ravines) {
        Generator g; setupGenerator(&g,MC_1_2_5,0); applySeed(&g,DIM_OVERWORLD,0);
        r125::Terrain t(0); auto blocks=t.generateSurface(g,v.cx,v.cz);
        r125::CaveCarver().generate(g,0,v.cx,v.cz,blocks);
        check(hashBytes(blocks)==v.caves,"pre-ravine cave hash");
        r125::RavineCarver().generate(g,0,v.cx,v.cz,blocks);
        auto h=hashBytes(blocks);
        if(h!=v.full) std::cerr<<"ravine chunk="<<v.cx<<","<<v.cz<<" actual="<<std::hex<<h<<" expected="<<v.full<<std::dec<<'\n';
        check(h==v.full,"ravine-carved block hash");
    }
    struct F { std::uint64_t seed; int cx,cz; std::uint64_t hash; };
    const F full[]={
        {0ULL,0,0,0x63441b9652a943ceULL},{0ULL,-3,7,0x9732286d2533ff0dULL},{0ULL,12,-9,0xb2cd1353964bbf36ULL},
        {1ULL,0,0,0x95d22bfea1c401f1ULL},{1ULL,-3,7,0xf6072c6aca036586ULL},{1ULL,12,-9,0x22f93cbf2b7f3b61ULL},
        {~0ULL,0,0,0xf7e9a1706cfa046fULL},{~0ULL,-3,7,0x3fbe6f0bf08a46cfULL},{~0ULL,12,-9,0xa00726f61149e833ULL},
        {1234567890123456789ULL,0,0,0x2aa8f8449bbbc0b8ULL},
        {1234567890123456789ULL,-3,7,0x8925266bb4052e3fULL},
        {1234567890123456789ULL,12,-9,0x7605ea6c36f25348ULL},
    };
    bool checkedSuppliedDensity=false;
    for(const auto& v:full) {
        Generator g; setupGenerator(&g,MC_1_2_5,0);applySeed(&g,DIM_OVERWORLD,v.seed);
        r125::Terrain t(v.seed);
        check(hashBytes(r125::generateFullChunk(g,t,v.seed,v.cx,v.cz))==v.hash,"complete terrain chunk hash");
        if(!checkedSuppliedDensity){const auto density=t.generateDensity(g,v.cx,v.cz);
            check(hashBytes(r125::generateFullChunk(g,t,v.seed,v.cx,v.cz,&density))==v.hash,"reused density produces identical complete chunk");checkedSuppliedDensity=true;}
    }
}

void testDetectorGeometry() {
    constexpr int W=48,D=48,H=128,TOTAL=W*D*H;
    auto at=[=](int x,int z,int y){return (x*D+z)*H+y;};
    std::vector<std::uint8_t> v(TOTAL,0);
    for(int x=14;x<=20;++x) for(int z=20;z<=24;++z) for(int y=80;y<=82;++y) v[at(x,z,y)]=1;
    v[at(25,22,81)]=1;
    auto hits=r125::analyzeWindow(v,0,0,50);
    check(hits.size()==1,"multi-chunk floating island detected once");
    if(hits.size()==1) {
        const auto& a=hits[0];
        check(a.blocks==105,"floating island size");
        check(a.minX==-2&&a.maxX==4&&a.minZ==4&&a.maxZ==8&&a.minY==80&&a.maxY==82,"floating island world bounding box");
        check(a.airGap==4,"floating island Manhattan separation");
    }

    std::fill(v.begin(),v.end(),0);
    for(int y=0;y<=80;++y) v[at(22,22,y)]=1;
    for(int x=18;x<=26;++x) for(int z=18;z<=26;++z) v[at(x,z,80)]=1;
    check(r125::analyzeWindow(v,0,0,20).empty(),"mountain overhang connected to ground rejected");

    std::fill(v.begin(),v.end(),0);
    for(int x=0;x<=20;++x) v[at(x,22,85)]=1;
    check(r125::analyzeWindow(v,0,0,5).empty(),"component truncated by window boundary rejected");
}

void testVanillaCandidateWindows() {
    struct V { std::uint64_t seed; int cx,cz; std::uint64_t hash; };
    const V chunks[]={
        {58,-2,0,0xa7c7ea5ee2572bf8ULL},{58,-2,1,0x747d72d03b37b37bULL},{58,-2,2,0x5f05aba6ce847898ULL},
        {58,-1,0,0x82dd82504aead941ULL},{58,-1,1,0x63cef7c775c5f3a4ULL},{58,-1,2,0xb923c47510ead6b6ULL},
        {58,0,0,0x6211ba3b2c9249a5ULL},{58,0,1,0x14605b7dc0273e6bULL},{58,0,2,0x56dc7695bdaf2adbULL},
        {194,-1,-1,0x38ad16d402d18a81ULL},{194,-1,0,0xc18fe3cf03628965ULL},{194,-1,1,0x4e631c3bd2814f6eULL},
        {194,0,-1,0xc11f65cc8be75ba4ULL},{194,0,0,0xc95e520faa37e5d8ULL},{194,0,1,0x84c306b9ea791ed4ULL},
        {194,1,-1,0xcf3b62f2e656006dULL},{194,1,0,0x6bca214ed543bb63ULL},{194,1,1,0x73b5f8e957ac446eULL},
    };
    for(auto v:chunks) {
        Generator g;setupGenerator(&g,MC_1_2_5,0);applySeed(&g,DIM_OVERWORLD,v.seed);r125::Terrain t(v.seed);
        check(hashBytes(r125::generateFullChunk(g,t,v.seed,v.cx,v.cz))==v.hash,"candidate-window chunk matches vanilla");
    }
    for(auto seed: {58ULL,194ULL}) {
        Generator g;setupGenerator(&g,MC_1_2_5,0);applySeed(&g,DIM_OVERWORLD,seed);r125::Terrain t(seed);
        int cx=seed==58?-1:0,cz=seed==58?1:0;
        auto hits=r125::findDetached(g,t,cx,cz,20);
        check(hits.size()==1,"verified vanilla multi-chunk window has one detached island");
        if(hits.size()==1&&seed==58) check(hits[0].blocks==281&&hits[0].airGap==13,"seed 58 island metrics");
        if(hits.size()==1&&seed==194) check(hits[0].blocks==23&&hits[0].airGap==5,"seed 194 island metrics");
    }
    {
        const std::uint64_t seed=58;Generator g;setupGenerator(&g,MC_1_2_5,0);applySeed(&g,DIM_OVERWORLD,seed);r125::Terrain t(seed);
        r125::AdaptiveDetector detector([&](int cx,int cz){return r125::generateFullChunk(g,t,seed,cx,cz);});
        std::vector<r125::Island> all;
        for(int cx=-2;cx<=2;++cx)for(int cz=-2;cz<=2;++cz)
            if(r125::chunkContainsExtremeHills(g,cx,cz)){auto h=detector.scanChunk(cx,cz,20);all.insert(all.end(),h.begin(),h.end());}
        int matching=0;for(const auto& a:all)if(a.blocks==281&&a.minX==-2&&a.maxX==5&&a.minZ==14&&a.maxZ==24&&a.airGap==13)++matching;
        check(matching==1,"seed 58 adaptive discovery retained and globally deduplicated");
    }
}

r125::ChunkBlocks syntheticChunk(int cx,int cz,const std::function<bool(int,int,int)>& solid) {
    r125::ChunkBlocks out{};
    for(int x=0;x<16;++x)for(int z=0;z<16;++z)for(int y=0;y<128;++y)
        if(solid(cx*16+x,y,cz*16+z))out[(x*16+z)*128+y]=1;
    return out;
}

void testAdaptiveDetector() {
    auto ground=[](int,int y,int){return y==0;};
    auto fourChunks=[&](int x,int y,int z){
        return ground(x,y,z)||(x>=14&&x<=31&&z>=14&&z<=31&&y>=80&&y<=81);
    };
    r125::AdaptiveDetector d4([&](int x,int z){return syntheticChunk(x,z,fourChunks);});
    auto h4=d4.scanChunk(0,0,1);
    check(h4.size()==1,"adaptive island crossing four chunks detected");
    if(h4.size()==1){
        if(h4[0].blocks!=648||h4[0].chunksOccupied!=4)std::cerr<<"adaptive four-chunk actual blocks="<<h4[0].blocks<<" chunks="<<h4[0].chunksOccupied<<'\n';
        check(h4[0].blocks==648&&h4[0].chunksOccupied==4,"four-chunk island metrics");
        check(h4[0].horizontalFootprint==324&&h4[0].airGap==79,"four-chunk footprint and ground separation");
    }
    check(d4.scanChunk(1,0,1).empty()&&d4.scanChunk(0,1,1).empty(),"overlapping windows deduplicate component");

    // The component begins in the old 3x3 window but reaches a grounding
    // column beyond it (x=64, outside world x=-16..47).
    auto remoteGround=[&](int x,int y,int z){
        if(ground(x,y,z))return true;
        if(z==8&&y==80&&x>=8&&x<=64)return true;
        return x==64&&z==8&&y<=80;
    };
    r125::AdaptiveDetector dg([&](int x,int z){return syntheticChunk(x,z,remoteGround);});
    check(dg.scanChunk(0,0,1).empty(),"overhang grounded outside original window rejected");
    check(dg.stats().groundedComponents>0&&dg.cachedChunks()>=5,"grounded component expanded beyond 3x3 window");

    auto nearby=[&](int x,int y,int z){
        return ground(x,y,z)||((y==90||y==91)&&z>=2&&z<=4&&((x>=2&&x<=5)||(x>=8&&x<=11)));
    };
    r125::AdaptiveDetector dn([&](int x,int z){return syntheticChunk(x,z,nearby);});
    auto hn=dn.scanChunk(0,0,1);
    check(hn.size()==2,"two nearby disconnected islands remain distinct");
    if(hn.size()==2)check(hn[0].blocks==24&&hn[1].blocks==24,"nearby island sizes");

    auto negative=[&](int x,int y,int z){
        return ground(x,y,z)||(x>=-17&&x<=-14&&z>=-17&&z<=-14&&y==85);
    };
    r125::AdaptiveDetector dncoord([&](int x,int z){return syntheticChunk(x,z,negative);});
    auto neg=dncoord.scanChunk(-1,-1,1);
    check(neg.size()==1,"negative chunk-boundary island detected");
    if(neg.size()==1)check(neg[0].minX==-17&&neg[0].maxX==-14&&neg[0].chunksOccupied==4,"negative coordinate floor division");

    r125::ExpansionLimits tight;tight.maxChunksPerComponent=2;tight.maxBlocksPerComponent=0;tight.maxAirNodes=100000;
    r125::AdaptiveDetector dl([&](int x,int z){return syntheticChunk(x,z,fourChunks);},tight);
    auto limited=dl.resolve({14,80,14});
    check(limited.resolution==r125::Resolution::Indeterminate,"expansion safety limit yields indeterminate");
    check(dl.scanChunk(0,0,1).empty(),"indeterminate component is never emitted as island");
}
}

int main() {
    testRng(); testNoise(); testBiomes(); testEdgeBiomeFilter(); testDensity(); testChunkStages(); testDetectorGeometry(); testAdaptiveDetector(); testVanillaCandidateWindows();
    if(failures) { std::cerr<<failures<<" test assertion(s) failed\n"; return 1; }
    std::cout<<"All R1.2.5 reference-vector tests passed\n";
    return 0;
}
