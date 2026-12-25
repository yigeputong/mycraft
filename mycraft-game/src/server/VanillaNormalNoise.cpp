#include "game/server/VanillaNormalNoise.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <utility>
namespace mg::server::vanilla {
namespace {
constexpr double kHalfRoundOff = 16777215.999999998; // nextDown(16777216.0), GradientNoise.HALF_ROUND_OFF
constexpr double kInputFactor = 1.0181268882175227;
constexpr double kPerlinStdDev = 0.2702247831245211;
constexpr std::uint64_t kGolden = 0x9E3779B97F4A7C15ULL;
constexpr std::array<std::array<int,3>,16> kGradients = {{{1,1,0},{-1,1,0},{1,-1,0},{-1,-1,0},{1,0,1},{-1,0,1},{1,0,-1},{-1,0,-1},{0,1,1},{0,-1,1},{0,1,-1},{0,-1,-1},{1,1,0},{0,-1,1},{-1,1,0},{0,-1,-1}}};
double Wrap(double x) noexcept {
    if (x >= -kHalfRoundOff && x < kHalfRoundOff) return x;
    return x - std::floor(x / 3.3554432E7 + 0.5) * 3.3554432E7;
}
float Smoothstep(float x) noexcept { return x*x*x*(x*(x*6.0F-15.0F)+10.0F); }
float GradDot(int hash,float x,float y,float z) noexcept { const auto& g=kGradients[static_cast<std::size_t>(hash)&15U]; return static_cast<float>(g[0])*x+static_cast<float>(g[1])*y+static_cast<float>(g[2])*z; }
std::uint32_t Rotl(std::uint32_t x,int n) noexcept { return (x<<n)|(x>>(32-n)); }
std::uint64_t Rotl64(std::uint64_t x,int n) noexcept { return std::rotl(x,n); }
std::uint64_t Mix(std::uint64_t z) noexcept {
    z=(z^(z>>30))*0xBF58476D1CE4E5B9ULL;
    z=(z^(z>>27))*0x94D049BB133111EBULL;
    return z^(z>>31);
}
// Compact MD5 (RFC 1321) for com.google.common.hash.Hashing.md5().hashString(name, UTF_8).
std::array<std::uint8_t,16> Md5(const std::string& text) {
    static constexpr std::array<std::uint32_t,64> k = {
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
    static constexpr std::array<int,64> s = {7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21};
    std::vector<std::uint8_t> m(text.begin(),text.end());
    const std::uint64_t bitLength=static_cast<std::uint64_t>(m.size())*8ULL;
    m.push_back(0x80);
    while(m.size()%64!=56) m.push_back(0);
    for(int i=0;i<8;++i) m.push_back(static_cast<std::uint8_t>((bitLength>>(8*i))&0xFF));
    std::uint32_t a0=0x67452301,b0=0xefcdab89,c0=0x98badcfe,d0=0x10325476;
    for(std::size_t off=0;off<m.size();off+=64){
        std::array<std::uint32_t,16> w{};
        for(int i=0;i<16;++i) for(int b=0;b<4;++b) w[static_cast<std::size_t>(i)]|=static_cast<std::uint32_t>(m[off+static_cast<std::size_t>(4*i+b)])<<(8*b);
        std::uint32_t a=a0,b=b0,c=c0,d=d0;
        for(int i=0;i<64;++i){
            std::uint32_t f; int g;
            if(i<16){f=(b&c)|(~b&d);g=i;}
            else if(i<32){f=(d&b)|(~d&c);g=(5*i+1)%16;}
            else if(i<48){f=b^c^d;g=(3*i+5)%16;}
            else{f=c^(b|~d);g=(7*i)%16;}
            const std::uint32_t tmp=d; d=c; c=b; b=b+Rotl(a+f+k[static_cast<std::size_t>(i)]+w[static_cast<std::size_t>(g)],s[static_cast<std::size_t>(i)]); a=tmp;
        }
        a0+=a; b0+=b; c0+=c; d0+=d;
    }
    std::array<std::uint8_t,16> out{};
    const std::array<std::uint32_t,4> state={a0,b0,c0,d0};
    for(std::size_t i=0;i<4;++i) for(int b=0;b<4;++b) out[4*i+static_cast<std::size_t>(b)]=static_cast<std::uint8_t>((state[i]>>(8*b))&0xFF);
    return out;
}
}
Random128 SeedFromString(const std::string& text) {
    const auto d=Md5(text); Random128 r{};
    for(int i=0;i<8;++i){ r.lo|=static_cast<std::uint64_t>(d[static_cast<std::size_t>(i)])<<(8*i); r.hi|=static_cast<std::uint64_t>(d[static_cast<std::size_t>(8+i)])<<(8*i); }
    return r;
}
Random128 UpgradeSeed(std::uint64_t seed) {
    const std::uint64_t low=seed^0x6A09E667F3BCC909ULL;
    const std::uint64_t high=low+kGolden;
    return {Mix(low),Mix(high)};
}
Xoroshiro128pp::Xoroshiro128pp(std::uint64_t lo,std::uint64_t hi):m_lo(lo),m_hi(hi) {
    if((m_lo|m_hi)==0ULL){m_lo=static_cast<std::uint64_t>(-7046029254386353131LL);m_hi=7640891576956012809ULL;}
}
std::uint64_t Xoroshiro128pp::nextLong() noexcept {
    const std::uint64_t s0=m_lo; std::uint64_t s1=m_hi;
    const std::uint64_t result=Rotl64(s0+s1,17)+s0;
    s1^=s0; m_lo=Rotl64(s0,49)^s1^(s1<<21); m_hi=Rotl64(s1,28); return result;
}
std::int32_t Xoroshiro128pp::nextInt() noexcept { return static_cast<std::int32_t>(nextLong()); }
std::int32_t Xoroshiro128pp::nextIntBounded(std::int32_t bound) noexcept {
    std::uint64_t bits=static_cast<std::uint64_t>(static_cast<std::uint32_t>(nextInt()));
    std::uint64_t multiplied=bits*static_cast<std::uint64_t>(bound);
    std::uint64_t fractional=multiplied&0xFFFFFFFFULL;
    if(fractional<static_cast<std::uint64_t>(bound)){
        const std::uint64_t start=static_cast<std::uint64_t>((0u-static_cast<std::uint32_t>(bound))%static_cast<std::uint32_t>(bound));
        while(fractional<start){ bits=static_cast<std::uint64_t>(static_cast<std::uint32_t>(nextInt())); multiplied=bits*static_cast<std::uint64_t>(bound); fractional=multiplied&0xFFFFFFFFULL; }
    }
    return static_cast<std::int32_t>(multiplied>>32);
}
double Xoroshiro128pp::nextDouble() noexcept { return static_cast<double>(nextLong()>>11)*0x1.0p-53; }
PerlinNoise::PerlinNoise(Xoroshiro128pp& random) {
    m_offsetX=random.nextDouble()*256.0; m_offsetY=random.nextDouble()*256.0; m_offsetZ=random.nextDouble()*256.0;
    std::array<int,256> p{}; std::iota(p.begin(),p.end(),0);
    for(int i=0;i<256;++i){ const int offset=random.nextIntBounded(256-i); std::swap(p[static_cast<std::size_t>(i)],p[static_cast<std::size_t>(offset+i)]); }
    for(int i=0;i<256;++i) m_perm[static_cast<std::size_t>(i)]=static_cast<std::uint8_t>(p[static_cast<std::size_t>(i)]);
}
float PerlinNoise::Get(double x,double y) const noexcept { return Get(Wrap(x),0.0,Wrap(y)); }
float PerlinNoise::Get(double _x,double _y,double _z) const noexcept {
    const double x=Wrap(_x)+m_offsetX,y=Wrap(_y)+m_offsetY,z=Wrap(_z)+m_offsetZ;
    const int fx=static_cast<int>(std::floor(x)),fy=static_cast<int>(std::floor(y)),fz=static_cast<int>(std::floor(z));
    return SampleAndLerp(fx,fy,fz,static_cast<float>(x-fx),static_cast<float>(y-fy),static_cast<float>(z-fz),static_cast<float>(y-fy));
}
float PerlinNoise::SampleAndLerp(int x,int y,int z,float rx,float ry,float rz,float originalRy) const noexcept {
    const auto permute=[this](int v){ return static_cast<int>(m_perm[static_cast<std::size_t>(v)&255U]); };
    const int x0=permute(x),x1=permute(x+1);
    const int xy00=permute(x0+y),xy01=permute(x0+y+1),xy10=permute(x1+y),xy11=permute(x1+y+1);
    const float d000=GradDot(permute(xy00+z),rx,ry,rz), d100=GradDot(permute(xy10+z),rx-1.0F,ry,rz), d010=GradDot(permute(xy01+z),rx,ry-1.0F,rz), d110=GradDot(permute(xy11+z),rx-1.0F,ry-1.0F,rz);
    const float d001=GradDot(permute(xy00+z+1),rx,ry,rz-1.0F), d101=GradDot(permute(xy10+z+1),rx-1.0F,ry,rz-1.0F), d011=GradDot(permute(xy01+z+1),rx,ry-1.0F,rz-1.0F), d111=GradDot(permute(xy11+z+1),rx-1.0F,ry-1.0F,rz-1.0F);
    const auto lerp=[](float a,float p0,float p1){ return p0+a*(p1-p0); };
    const float a=Smoothstep(rx),b=Smoothstep(originalRy),c=Smoothstep(rz);
    const float l00=lerp(a,d000,d100),l10=lerp(a,d010,d110),l01=lerp(a,d001,d101),l11=lerp(a,d011,d111);
    return lerp(c,lerp(b,l00,l10),lerp(b,l01,l11));
}
struct NormalNoise::Impl {
    struct Layer { PerlinNoise noise; double frequency=1.0; float amplitude=1.0F; Layer(PerlinNoise n,double f,float a):noise(std::move(n)),frequency(f),amplitude(a){} };
    std::vector<Layer> layers;
    double normalization=0.0;
};
NormalNoise::NormalNoise(std::uint64_t world_seed,const std::string& name,int base_octave,double base_amplitude,int octave_count,const std::vector<double>& amplitude_modifiers):m_impl(std::make_unique<Impl>()) {
    struct Oct { double frequency; double amplitude; };
    std::vector<Oct> octs;
    double amp = base_amplitude * std::pow(0.5,-(octave_count-1)) / (std::pow(0.5,-octave_count)-1.0);
    double freq=1.0;
    for(int i=0;i<octave_count;++i){
        const double modifier=i<static_cast<int>(amplitude_modifiers.size())?amplitude_modifiers[static_cast<std::size_t>(i)]:1.0;
        if(modifier!=0.0) octs.push_back({freq,amp*modifier});
        freq*=2.0; amp*=0.5;
    }
    double sumAbs=0.0,sumSq=0.0;
    for(const auto& o:octs){ sumAbs+=std::abs(o.amplitude); sumSq+=(kPerlinStdDev*o.amplitude)*(kPerlinStdDev*o.amplitude); }
    const double targetDeviation=sumAbs/3.0;
    m_impl->normalization=sumSq>0.0?targetDeviation/(std::sqrt(sumSq)*std::sqrt(2.0)):0.0;
    // RandomState owns a positional factory for the world seed; each named noise starts from
    // factory.fromHashOf(identifier("minecraft:"+baseName)), then forks twice for its octave factories.
    const Random128 root=UpgradeSeed(world_seed); Xoroshiro128pp worldRandom(root.lo,root.hi);
    const std::uint64_t worldLo=worldRandom.nextLong(), worldHi=worldRandom.nextLong();
    const std::string identifier=name.find(':')==std::string::npos?"minecraft:"+name:name;
    const Random128 nh=SeedFromString(identifier);
    Xoroshiro128pp noiseRandom(nh.lo^worldLo,nh.hi^worldHi);
    const std::uint64_t fLo=noiseRandom.nextLong(), fHi=noiseRandom.nextLong(), sLo=noiseRandom.nextLong(), sHi=noiseRandom.nextLong();
    const double baseFrequency=std::pow(2.0,static_cast<double>(base_octave));
    m_impl->layers.reserve(octs.size()*2);
    for(std::size_t i=0;i<octs.size();++i){
        const std::string octaveSeed="octave_"+std::to_string(base_octave+static_cast<int>(i));
        const Random128 h=SeedFromString(octaveSeed);
        Xoroshiro128pp firstSource(h.lo^fLo,h.hi^fHi);
        Xoroshiro128pp secondSource(h.lo^sLo,h.hi^sHi);
        const float factor=static_cast<float>(m_impl->normalization*octs[i].amplitude);
        const double frequency=baseFrequency*octs[i].frequency;
        m_impl->layers.emplace_back(PerlinNoise(firstSource),frequency,factor);
        m_impl->layers.emplace_back(PerlinNoise(secondSource),frequency*kInputFactor,factor);
    }
}
NormalNoise::~NormalNoise()=default;
NormalNoise::NormalNoise(NormalNoise&&) noexcept=default;
NormalNoise& NormalNoise::operator=(NormalNoise&&) noexcept=default;
double NormalNoise::NormalizationFactor() const noexcept { return m_impl->normalization; }
std::size_t NormalNoise::OctaveCount() const noexcept { return m_impl->layers.size()/2; }
float NormalNoise::Get(double x,double y) const noexcept {
    double value=0.0; for(const auto& l:m_impl->layers){ value+=static_cast<double>(l.amplitude)*static_cast<double>(l.noise.Get(x*l.frequency,y*l.frequency)); }
    return static_cast<float>(value);
}
float NormalNoise::Get(double x,double y,double z) const noexcept {
    double value=0.0; for(const auto& l:m_impl->layers){ value+=static_cast<double>(l.amplitude)*static_cast<double>(l.noise.Get(x*l.frequency,y*l.frequency,z*l.frequency)); }
    return static_cast<float>(value);
}
float PerlinNoise::GetSmeared(double _x,double _y,double _z,double fudgeYScale) const noexcept {
    const double x=Wrap(_x)+m_offsetX, y=Wrap(_y)+m_offsetY, z=Wrap(_z)+m_offsetZ;
    const int fx=static_cast<int>(std::floor(x)), fy=static_cast<int>(std::floor(y)), fz=static_cast<int>(std::floor(z));
    const double relY=y-static_cast<double>(fy);
    const double fudgeLimit=_y>=0.0 && _y<relY ? _y : relY;
    const double eps=static_cast<double>(1.0e-7F);
    const double fudge=std::floor(fudgeLimit/fudgeYScale+eps)*fudgeYScale;
    return SampleAndLerp(fx,fy,fz,static_cast<float>(x-fx),static_cast<float>(relY-fudge),static_cast<float>(z-fz),static_cast<float>(relY));
}
struct BlendedNoise::Impl {
    struct Layer { PerlinNoise noise; double frequency=1.0; float amplitude=1.0F; double fudgeY=0.0; Layer(PerlinNoise n,double f,float a,double fy):noise(std::move(n)),frequency(f),amplitude(a),fudgeY(fy){} };
    struct Stack { std::vector<Layer> layers; float Get(double x,double y,double z) const noexcept { float v=0.0F; for(const auto& l:layers) v+=l.amplitude*l.noise.GetSmeared(x*l.frequency,y*l.frequency,z*l.frequency,l.fudgeY); return v; } };
    Stack minLimit,maxLimit,main;
    double xzMultiplier=0.0,yMultiplier=0.0,xzFactor=1.0,yFactor=1.0;
    static Stack CreateFbm(Xoroshiro128pp& random,int firstOctave,double smearScaleY,double valueFactor) {
        const int octaves=-firstOctave+1;
        double factor=1.0;
        valueFactor/=std::pow(2.0,static_cast<double>(octaves))-1.0;
        Stack out; out.layers.reserve(static_cast<std::size_t>(octaves));
        for(int i=octaves-1;i>=0;--i){ const double fudge=smearScaleY*factor; out.layers.emplace_back(PerlinNoise(random),factor,static_cast<float>(valueFactor),fudge); factor/=2.0; valueFactor*=2.0; }
        return out;
    }
};
BlendedNoise::BlendedNoise(std::uint64_t world_seed,double xzScale,double yScale,double xzFactor,double yFactor,double smearScaleMultiplier):m_impl(std::make_unique<Impl>()) {
    const Random128 root=UpgradeSeed(world_seed); Xoroshiro128pp worldRandom(root.lo,root.hi);
    const std::uint64_t worldLo=worldRandom.nextLong(), worldHi=worldRandom.nextLong();
    const Random128 nh=SeedFromString("minecraft:terrain");
    Xoroshiro128pp random(nh.lo^worldLo,nh.hi^worldHi);
    const double xzMul=684.412*xzScale, yMul=684.412*yScale;
    const double limitSmearY=yMul*smearScaleMultiplier;
    const double mainSmearY=limitSmearY/yFactor;
    m_impl->minLimit=Impl::CreateFbm(random,-15,limitSmearY,0.9999847412109375);
    m_impl->maxLimit=Impl::CreateFbm(random,-15,limitSmearY,0.9999847412109375);
    m_impl->main=Impl::CreateFbm(random,-7,mainSmearY,12.75);
    m_impl->xzMultiplier=xzMul; m_impl->yMultiplier=yMul; m_impl->xzFactor=xzFactor; m_impl->yFactor=yFactor;
}
BlendedNoise::~BlendedNoise()=default;
BlendedNoise::BlendedNoise(BlendedNoise&&) noexcept=default;
BlendedNoise& BlendedNoise::operator=(BlendedNoise&&) noexcept=default;
float BlendedNoise::Get(double bx,double by,double bz) const noexcept {
    const auto& s=*m_impl;
    const float mn=s.minLimit.Get(bx*s.xzMultiplier,by*s.yMultiplier,bz*s.xzMultiplier);
    const float mx=s.maxLimit.Get(bx*s.xzMultiplier,by*s.yMultiplier,bz*s.xzMultiplier);
    const float raw=s.main.Get(bx*s.xzMultiplier/s.xzFactor,by*s.yMultiplier/s.yFactor,bz*s.xzMultiplier/s.xzFactor);
    float alpha=raw+0.5F; if(alpha<0.0F) alpha=0.0F; else if(alpha>1.0F) alpha=1.0F;
    if(alpha==0.0F) return mn; if(alpha==1.0F) return mx; return mn+alpha*(mx-mn);
}
} // namespace mg::server::vanilla
