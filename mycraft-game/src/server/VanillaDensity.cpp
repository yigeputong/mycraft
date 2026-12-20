#include "game/server/DensityFunction.h"
#include "game/server/VanillaDensity.h"
#include "VanillaOverworldData.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mg::server {
namespace {
using Fn = std::function<float(float,float,float)>;
std::string bare(std::string s){ const auto p=s.find(':'); return p==std::string::npos?s:s.substr(p+1); }
struct NoiseSpec { std::unique_ptr<PerlinNoise> perlin; int first=0; std::vector<float> amps; float xz=1.0F,y=1.0F; };
class Evaluator {
public:
 nlohmann::json data; std::unordered_map<std::string,Fn> defs; std::unordered_map<std::string,NoiseSpec> noises; std::unordered_map<std::string,bool> building;
 explicit Evaluator(uint32_t seed){ data=nlohmann::json::parse(vanilla_data::kOverworldSurfaceAndNoises); uint32_t idx=0; for(const auto& [name,j]:data["noises"].items()){ NoiseSpec s; std::uint64_t h=1469598103934665603ULL; for(unsigned char c:name){h^=c;h*=1099511628211ULL;} s.perlin=std::make_unique<PerlinNoise>(static_cast<uint32_t>(h)^seed^(0x9e3779b9U*(idx+1))); s.first=j.value("base_octave",j.value("firstOctave",0)); s.xz=j.value("xz_scale",1.0F); s.y=j.value("y_scale",1.0F); const float base=j.value("base_amplitude",1.0F); std::vector<float> mods=j.value("amplitude_modifiers",std::vector<float>{}); int count=j.value("octave_count",static_cast<int>(mods.size())); if(count<=0) count=1; s.amps.resize(static_cast<size_t>(count)); double sum=0,sq=0; for(int i=0;i<count;++i){ const float m=i<(int)mods.size()?mods[i]:1.0F; const double initial=static_cast<double>(base)*std::pow(0.5,-(count-1))/(std::pow(0.5,-count)-1.0); s.amps[i]=static_cast<float>(initial*std::pow(0.5,i)*m); sum+=std::abs(s.amps[i]); sq+=s.amps[i]*s.amps[i]; } const double norm=sum>0? (sum/3.0)/(0.3821*std::sqrt(sq)):0.0; for(float& a:s.amps) a=static_cast<float>(a*norm); noises[name]=std::move(s); ++idx; } }
 float named(const std::string& raw,float x,float y,float z) const { const std::string name=bare(raw); const auto it=noises.find(name); if(it==noises.end()) return 0.0F; const NoiseSpec& s=it->second; double v=0.0; for(size_t i=0;i<s.amps.size();++i){ const float f=std::ldexp(1.0F,s.first+static_cast<int>(i)); if(y==0.0F) v+=s.amps[i]*s.perlin->Noise2D(x*s.xz*f,z*s.xz*f); else v+=s.amps[i]*s.perlin->Noise3D(x*s.xz*f,y*s.y*f,z*s.xz*f); } // Perlin implementation amplitude calibration: calibrate raw gradient-noise units to NormalNoise output range.
 return static_cast<float>(v) * 2.0F; }
 Fn def(const std::string& raw){ if(raw==data["root"].get<std::string>()||bare(raw)=="overworld/preliminary_surface_level"){ auto it=defs.find("overworld/preliminary_surface_level"); if(it!=defs.end())return it->second; auto f=build(data["preliminary"]); defs["overworld/preliminary_surface_level"]=f; return f; } const std::string key=bare(raw); auto found=defs.find(key); if(found!=defs.end()) return found->second; auto jt=data["defs"].find(raw); if(jt==data["defs"].end()) jt=data["defs"].find("minecraft:"+key); if(jt==data["defs"].end()){ auto jt2=data["defs"].find("minecraft:overworld/"+key); if(jt2!=data["defs"].end()) jt=jt2; } if(jt==data["defs"].end()) return [](float,float,float){return 0.0F;}; const auto json=*jt; auto f=build(json); defs[key]=f; return f; }
 Fn build(const nlohmann::json& j){ if(j.is_number()){ float v=j.get<float>(); return [v](float,float,float){return v;}; } if(j.is_string()) return def(j.get<std::string>()); const std::string t=bare(j.value("type",""));
  if(t=="constant"){float v=j.at("value").get<float>(); return [v](float,float,float){return v;};}
  auto bin=[&](const char* ka,const char* kb,int op){ Fn a=build(j.at(ka)),b=build(j.at(kb)); return [a,b,op](float x,float y,float z){float u=a(x,y,z),v=b(x,y,z); if(op==0)return u+v; if(op==1)return u*v; if(op==2)return u-v; if(op==3)return v==0?0:u/v; if(op==4)return std::min(u,v); return std::max(u,v);};};
  if(t=="add")return bin("left","right",0); if(t=="mul")return bin("left","right",1); if(t=="sub")return bin("left","right",2); if(t=="div")return bin("left","right",3); if(t=="min")return bin("left","right",4); if(t=="max")return bin("left","right",5);
  if(t=="clamp"){Fn a=build(j.at("input"));float mn=j.at("min").get<float>(),mx=j.at("max").get<float>();return [a,mn,mx](float x,float y,float z){return std::clamp(a(x,y,z),mn,mx);};}
  if(t=="quarter_negative"||t=="half_negative"){Fn a=build(j.at("input"));float q=t=="half_negative"?0.5F:0.25F;return [a,q](float x,float y,float z){float v=a(x,y,z);return v>0?v:v*q;};}
  if(t=="abs"||t=="square"||t=="cube"){Fn a=build(j.at("input"));return [a,t](float x,float y,float z){float v=a(x,y,z);return t=="abs"?std::abs(v):(t=="square"?v*v:v*v*v);};}
  if(t=="gradient"){const std::string axis=j.value("axis","y");float f=j.at("from_coordinate").get<float>(),to=j.at("to_coordinate").get<float>(),fv=j.at("from_value").get<float>(),tv=j.at("to_value").get<float>();return [axis,f,to,fv,tv](float x,float y,float z){float c=axis=="x"?x:(axis=="z"?z:y);if(c<=f)return fv;if(c>=to)return tv;return fv+(c-f)/(to-f)*(tv-fv);};}
  if(t=="lerp"){Fn a=build(j.at("alpha")),f=build(j.at("first")),s=build(j.at("second"));return [a,f,s](float x,float y,float z){float u=f(x,y,z),v=s(x,y,z);return u+a(x,y,z)*(v-u);};}
  if(t=="blend_alpha"){return [](float,float,float){return 1.0F;};} if(t=="blend_offset"){return [](float,float,float){return -0.50375F;};}
  if(t=="noise"||t=="old_blended_noise"){const std::string name=j.value("noise",""); Fn sx=nullptr,sz=nullptr;if(j.contains("shift_x"))sx=build(j.at("shift_x"));if(j.contains("shift_z"))sz=build(j.at("shift_z")); if(t=="noise"&&!name.empty()) return [this,name,sx,sz](float x,float y,float z){float dx=sx?sx(x,y,z):0.0F,dz=sz?sz(x,y,z):0.0F;return named(name,x+dx,y,z+dz);}; return [this](float x,float y,float z){return named("continentalness",x,y,z);};}
  if(t=="shift_a"||t=="shift_b"){const std::string name=bare(j.value("noise","offset"));bool a=t=="shift_a";return [this,name,a](float x,float y,float z){return named(name,a?x:z,y,a?z:x)*4.0F;};}
  if(t=="cache"||t=="flat_cache"||t=="interpolated")return build(j.at("input"));
  if(t=="spline"){return spline(j.at("spline"));}
  if(t.empty()&&j.contains("coordinate")&&j.contains("points")){return spline(j);}
  if(t=="find_top_surface"){Fn d=build(j.at("density"));Fn upper=build(j.at("upper_bound"));float lower=j.at("lower_bound").get<float>();int cell=j.value("cell_height",8);return [d,upper,lower,cell](float x,float,float z){int hi=static_cast<int>(std::floor(upper(x,0,z)));int lo=static_cast<int>(std::floor(lower));for(int yy=hi;yy>=lo;yy-=cell){if(d(x,static_cast<float>(yy),z)>0.0F)return static_cast<float>(yy);}return lower;};}
  return [](float,float,float){return 0.0F;}; }
 Fn spline(const nlohmann::json& s){ Fn coord=build(s.at("coordinate")); struct P{Fn value;float deriv;float loc;}; std::vector<P> pts; for(const auto& q:s.at("points")){ P p; p.loc=q.at("location").get<float>(); p.deriv=q.value("derivative",0.0F); p.value=build(q.at("value")); pts.push_back(std::move(p)); } return [coord,pts](float x,float y,float z){float u=coord(x,y,z); if(pts.empty())return 0.0F; if(u<=pts.front().loc)return pts.front().value(x,y,z); if(u>=pts.back().loc)return pts.back().value(x,y,z); for(size_t i=1;i<pts.size();++i){ if(u<=pts[i].loc){ const P&a=pts[i-1];const P&b=pts[i]; float h=b.loc-a.loc; float t=(u-a.loc)/h; float t2=t*t,t3=t2*t; float h00=2*t3-3*t2+1,h10=t3-2*t2+t,h01=-2*t3+3*t2,h11=t3-t2; float va=a.value(x,y,z),vb=b.value(x,y,z); return h00*va+h10*h*a.deriv+h01*vb+h11*h*b.deriv; }} return 0.0F; }; }
};
} // namespace
struct VanillaOverworldDensity::Impl{ Evaluator ev; Impl(uint32_t seed):ev(seed){} };
VanillaOverworldDensity::VanillaOverworldDensity(uint32_t world_seed,const PerlinNoise&):m_impl(std::make_unique<Impl>(world_seed)){}
VanillaOverworldDensity::~VanillaOverworldDensity()=default;
float VanillaOverworldDensity::SurfaceHeight(int wx,int wz) const { return m_impl->ev.def("minecraft:overworld/preliminary_surface_level")(static_cast<float>(wx),0.0F,static_cast<float>(wz)); }
float VanillaOverworldDensity::DensityAt(int wx,int wy,int wz) const { return m_impl->ev.def("minecraft:overworld/preliminary_surface_level")(static_cast<float>(wx),static_cast<float>(wy),static_cast<float>(wz)); }
float VanillaOverworldDensity::Probe(const char* node,int wx,int wz) const { return m_impl->ev.def(node)(static_cast<float>(wx),0.0F,static_cast<float>(wz)); }
float VanillaOverworldDensity::ClimateTemperature(int wx,int wz) const { return m_impl->ev.named("temperature",static_cast<float>(wx),0.0F,static_cast<float>(wz)); }
float VanillaOverworldDensity::ClimateVegetation(int wx,int wz) const { return m_impl->ev.named("vegetation",static_cast<float>(wx),0.0F,static_cast<float>(wz)); }
float VanillaOverworldDensity::ClimateContinentalness(int wx,int wz) const { return m_impl->ev.named("continentalness",static_cast<float>(wx),0.0F,static_cast<float>(wz)); }
float VanillaOverworldDensity::ClimateErosion(int wx,int wz) const { return m_impl->ev.named("erosion",static_cast<float>(wx),0.0F,static_cast<float>(wz)); }
float VanillaOverworldDensity::ClimateRidges(int wx,int wz) const { return m_impl->ev.def("minecraft:overworld/ridges_folded")(static_cast<float>(wx),0.0F,static_cast<float>(wz)); }
} // namespace mg::server