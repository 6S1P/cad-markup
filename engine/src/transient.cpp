#include "transient.h"
#include <algorithm>
#include <cmath>
#include <numeric>
#include <set>
#include <stdexcept>
#include <tuple>

namespace cad::fea {
namespace {
using Tri=std::array<int,3>;
void require(bool ok, const std::string& why) { if(!ok) throw std::invalid_argument(why); }
Vec3 xyz(const json& a) {
  require(a.is_array() && a.size()==3,"Expected an XYZ vector");
  return {a.at(0),a.at(1),a.at(2)};
}
double length(Vec3 p) {return std::sqrt(dot(p,p));}
struct Box {
  Vec3 lo{1e30,1e30,1e30},hi{-1e30,-1e30,-1e30};
  void add(Vec3 p) {
    lo={std::min(lo.x,p.x),std::min(lo.y,p.y),std::min(lo.z,p.z)};
    hi={std::max(hi.x,p.x),std::max(hi.y,p.y),std::max(hi.z,p.z)};
  }
  bool contains(Vec3 p,double r=0) const {
    return p.x>=lo.x-r && p.y>=lo.y-r && p.z>=lo.z-r &&
           p.x<=hi.x+r && p.y<=hi.y+r && p.z<=hi.z+r;
  }
};
Box box(const json& a) {return {xyz(a.at(0)),xyz(a.at(1))};}
struct Tet {
  std::array<int,4> ids;
  std::array<Vec3,4> grad;
  double volume;
};
struct Body {
  Surface3 surface;
  std::vector<Vec3> x,v,force;
  std::vector<double> mass,stress;
  std::vector<Tet> elements;
  std::vector<int> rim, loaded;
  std::vector<bool> fixed;
  std::vector<Box> bounds;
  Vec3 load;
  double mu=0,lambda=0,until=0,pitch=0,density=0;
  bool rigid=false;
};
Vec3 vertex(const Mesh& mesh,int i) {
  return {mesh.positions.at(3*i),mesh.positions.at(3*i+1),mesh.positions.at(3*i+2)};
}

// Fill the solid by even-odd intersections of X scanlines. Adjacent cells
// share corners and split along the same diagonals on each common face.
Body meshBody(const Input3& input, double h, double& dt) {
  Body b;
  b.surface.id=input.id;
  b.rigid=input.rigid;
  auto& points=b.surface.rest;
  const auto& m=input.mesh;
  require(!m.indices.empty(),"Empty part "+input.id);
  Box region;
  for(size_t i=0;i<m.positions.size()/3;++i) region.add(vertex(m,int(i)));
  auto& cfg=input.options;
  if(b.rigid) {
    for(size_t i=0;i<m.positions.size()/3;++i) points.push_back(vertex(m,int(i)));
    for(size_t i=0;i<m.indices.size();i+=3)
      b.surface.triangles.push_back({int(m.indices[i]),int(m.indices[i+1]),int(m.indices[i+2])});
    b.x=points;
    b.bounds.resize(b.surface.triangles.size());
    return b;
  }
  double E=cfg.at("youngMPa"),nu=cfg.at("poisson");
  b.density=cfg.at("densityKgM3").get<double>()*1e-12; // tonne/mm³
  require(E>0 && b.density>0 && nu>=0 && nu<0.49,"Invalid material for "+input.id);
  b.mu=E/(2*(1+nu)); b.lambda=E*nu/((1+nu)*(1-2*nu));
  const auto size=region.hi-region.lo;
  auto dim=[&](double a){require(a>0 && a/h<=500,"Invalid or excessive grid for "+input.id);return std::max(1,int(std::ceil(a/h)));};
  int nx=dim(size.x),ny=dim(size.y),nz=dim(size.z);
  require(double(nx)*ny*nz<=150000 && double(ny)*nz*m.indices.size()<3e8,"Increase mesh pitch for "+input.id);
  double dx=size.x/nx,dy=size.y/ny,dz=size.z/nz;
  b.pitch=std::min({dx,dy,dz});
  dt=std::min(dt,0.14*b.pitch*std::sqrt(b.density/(b.lambda+2*b.mu)));
  std::map<Tri,int> nodes;
  std::map<Tri,Tri> exterior;
  for(int z=0;z<nz;++z) for(int y=0;y<ny;++y) {
    const double Y=region.lo.y+(y+0.50000013)*dy,Z=region.lo.z+(z+0.50000031)*dz;
    std::vector<double> cuts;
    for(size_t t=0;t<m.indices.size();t+=3) {
      auto a=vertex(m,m.indices[t]),u=vertex(m,m.indices[t+1])-a,v=vertex(m,m.indices[t+2])-a;
      double det=u.y*v.z-u.z*v.y;
      if(std::abs(det)<1e-15) continue;
      double s=((Y-a.y)*v.z-(Z-a.z)*v.y)/det,r=((Z-a.z)*u.y-(Y-a.y)*u.z)/det;
      if(s>=0 && r>=0 && s+r<=1) cuts.push_back(a.x+u.x*s+v.x*r);
    }
    std::sort(cuts.begin(),cuts.end());
    cuts.erase(std::unique(cuts.begin(),cuts.end(),[](double a,double c){return std::abs(a-c)<1e-8;}),cuts.end());
    require(cuts.size()%2==0,"Open or ambiguous section in "+input.id);
    for(int x=0;x<nx;++x) {
      if((std::upper_bound(cuts.begin(),cuts.end(),region.lo.x+(x+.5)*dx)-cuts.begin())%2==0) continue;
      std::array<int,8> cell;
      for(int j=0;j<8;++j) {
        Tri key{x+(j&1),y+((j>>1)&1),z+((j>>2)&1)};
        auto [it,fresh]=nodes.emplace(key,int(points.size()));
        if(fresh) points.push_back(region.lo+Vec3{key[0]*dx,key[1]*dy,key[2]*dz});
        cell[j]=it->second;
      }
      Tri perm{0,1,2};
      do {
        std::array<int,4> ids{cell[0],cell[1<<perm[0]],cell[7-(1<<perm[2])],cell[7]};
        auto a=points[ids[0]],u=points[ids[1]]-a,v=points[ids[2]]-a,w=points[ids[3]]-a;
        const double det=dot(u,cross(v,w));
        Vec3 g1=cross(v,w)*(1/det),g2=cross(w,u)*(1/det),g3=cross(u,v)*(1/det);
        b.elements.push_back({ids,{(g1+g2+g3)*-1,g1,g2,g3},std::abs(det)/6});
        for(int j=0;j<4;++j) {
          Tri face={ids[(j+1)%4],ids[(j+2)%4],ids[(j+3)%4]},key=face;
          std::sort(key.begin(),key.end());
          if(exterior.erase(key)) continue;
          auto p=points[face[0]];
          if(dot(cross(points[face[1]]-p,points[face[2]]-p),points[ids[j]]-p)>0) std::swap(face[1],face[2]);
          exterior[key]=face;
        }
      } while(std::next_permutation(perm.begin(),perm.end()));
      require(b.elements.size()<=90000,"Increase mesh pitch for "+input.id);
    }
  }
  require(!points.empty(),"No mesh for "+input.id);
  std::set<int> rim;
  for(auto& [key,face]:exterior) {
    b.surface.triangles.push_back(face);
    rim.insert(key.begin(),key.end());
  }
  b.rim.assign(rim.begin(),rim.end());
  b.bounds.resize(exterior.size());
  b.x=points;
  b.mass.resize(points.size());
  b.force.resize(points.size());
  b.stress.resize(points.size());
  for(auto& e:b.elements) for(int i:e.ids) b.mass[i]+=b.density*e.volume/4;
  Vec3 initial=cfg.contains("velocity")?xyz(cfg.at("velocity")):Vec3{};
  for(int i=0;i<int(points.size());++i) {
    bool fixed=false;
    for(auto& a:cfg.value("supports",json::array())) fixed|=box(a).contains(points[i]);
    b.fixed.push_back(fixed);
    b.v.push_back(fixed?Vec3{}:initial);
    if(!fixed && cfg.contains("loadBox") && box(cfg["loadBox"]).contains(points[i])) b.loaded.push_back(i);
  }
  if(cfg.contains("supports") && !cfg.at("supports").empty())
    require(std::count(b.fixed.begin(),b.fixed.end(),true)>0,"No supported nodes in "+input.id);
  require(std::count(b.fixed.begin(),b.fixed.end(),false)>0,"Entire body fixed: "+input.id);
  if(cfg.contains("forceN")) {
    require(!b.loaded.empty(),"No free nodes in loadBox for "+input.id);
    b.load=xyz(cfg.at("forceN"))*(1./b.loaded.size());
    b.until=cfg.at("pulseMs").get<double>()*.001;
    require(b.until>0,"Expected a positive pulse duration");
  }
  return b;
}

void elastic(Body& b,double time) {
  std::fill(b.force.begin(),b.force.end(),Vec3{});
  std::fill(b.stress.begin(),b.stress.end(),0.);
  if(time<b.until) for(int i:b.loaded) b.force[i]=b.load;
  for(const auto& e:b.elements) {
    Vec3 x,y,z;
    for(int j=0;j<4;++j) {
      const int i=e.ids[j];
      Vec3 u=b.x[i]-b.surface.rest[i],g=e.grad[j];
      x=x+g*u.x; y=y+g*u.y; z=z+g*u.z;
    }
    double p=b.lambda*(x.x+y.y+z.z);
    double xx=2*b.mu*x.x+p, yy=2*b.mu*y.y+p, zz=2*b.mu*z.z+p;
    double xy=b.mu*(x.y+y.x), yz=b.mu*(y.z+z.y), zx=b.mu*(z.x+x.z);
    double vm=std::sqrt(std::max(0.,xx*xx+yy*yy+zz*zz-xx*yy-yy*zz-zz*xx+3*(xy*xy+yz*yz+zx*zx)));
    require(std::isfinite(vm) && std::max({length(x),length(y),length(z)})<.1,"Outside small-deformation range. Reduce load or time step.");
    for(int j=0;j<4;++j) {
      int i=e.ids[j];
      Vec3 g=e.grad[j];
      Vec3 traction{xx*g.x+xy*g.y+zx*g.z,xy*g.x+yy*g.y+yz*g.z,zx*g.x+yz*g.y+zz*g.z};
      b.force[i]=b.force[i]-traction*e.volume;
      b.stress[i]=std::max(vm,b.stress[i]);
    }
  }
}

// Frictionless node-to-triangle penalty contact. Use both directions for
// deformable pairs, and transfer the reaction to all three target nodes.
struct Tree {
  struct Branch { Box bounds; int a=0,b=0,begin=0,end=0; };
  std::vector<Branch> branches;
  std::vector<int> order;
  Body& b;
  int build(int l,int r) {
    int i=int(branches.size());
    branches.emplace_back();
    Box bounds;
    for(int j=l;j<r;++j) {
      auto& box=b.bounds[order[j]];
      bounds.add(box.lo); bounds.add(box.hi);
    }
    branches[i].bounds=bounds;
    if(r-l<=8) {branches[i].begin=l; branches[i].end=r; return i;}
    auto size=bounds.hi-bounds.lo;
    auto center=[&](int j) {
      auto p=b.bounds[j].lo+b.bounds[j].hi;
      return size.x>=std::max(size.y,size.z)?p.x:(size.y>=size.z?p.y:p.z);
    };
    int mid=(l+r)/2;
    std::nth_element(order.begin()+l,order.begin()+mid,order.begin()+r,[&](int a,int c){return center(a)<center(c);});
    int a=build(l,mid),c=build(mid,r);
    branches[i].a=a; branches[i].b=c;
    return i;
  }
  void refit(bool first=false) {
    if(!first && b.rigid) return;
    for(size_t j=0;j<b.bounds.size();++j) {
      auto& box=b.bounds[j];
      box={};
      for(auto k:b.surface.triangles[j]) box.add(b.x[k]);
    }
    if(first) {build(0,int(order.size()));return;}
    for(auto it=branches.rbegin();it!=branches.rend();++it) {
      it->bounds={};
      auto add=[&](Box box){it->bounds.add(box.lo);it->bounds.add(box.hi);};
      if(it->a) {add(branches[it->a].bounds);add(branches[it->b].bounds);}
      else for(int j=it->begin;j<it->end;++j) add(b.bounds[order[j]]);
    }
  }
  explicit Tree(Body& body):order(body.bounds.size()),b(body) {
    std::iota(order.begin(),order.end(),0); refit(true);
  }
  template<class F> void visit(int i,Vec3 p,double radius,const F& fn) const {
    const auto& n=branches[i];
    if(!n.bounds.contains(p,radius)) return;
    if(n.a) {visit(n.a,p,radius,fn);visit(n.b,p,radius,fn);}
    else for(int j=n.begin;j<n.end;++j) if(b.bounds[order[j]].contains(p,radius)) fn(b.surface.triangles[order[j]]);
  }
};
int interact(Body& a,Tree& tree,double dt) {
  auto& b=tree.b;
  double radius=.45*a.pitch;
  int count=0;
  for(auto i:a.rim) {
    Vec3 p=a.x[i],normal;
    double gap=radius;
    Tri tri{};
    double w[3]{};
    tree.visit(0,p,radius,[&](Tri f){
      Vec3 origin=b.x[f[0]],ab=b.x[f[1]]-origin,ac=b.x[f[2]]-origin;
      Vec3 n=cross(ab,ac),q=p-origin;
      const double det=dot(n,n);
      if(det<1e-24) return;
      double d=dot(n,q)/std::sqrt(det);
      if(std::abs(d)>=std::abs(gap)) return;
      double s=dot(cross(q,ac),n)/det,t=dot(cross(ab,q),n)/det;
      if(s<-1e-7 || t<-1e-7 || s+t>1.0000001) return;
      gap=d;normal=n*(1/std::sqrt(det));tri=f;
      w[0]=1-s-t;w[1]=s;w[2]=t;
    });
    if(gap>=-1e-10) continue;
    Vec3 relative=a.v[i];
    double inv=a.fixed[i]?0:1/a.mass[i];
    if(!b.rigid) for(int j=0;j<3;++j) {
      relative=relative-b.v[tri[j]]*w[j];
      if(!b.fixed[tri[j]]) inv+=w[j]*w[j]/b.mass[tri[j]];
    }
    if(!inv) continue;
    // Bound penalty stiffness by effective nodal mass and stable time step.
    double k=std::min(.25*a.mu*a.pitch,.08/(inv*dt*dt));
    double magnitude=std::max(0.,-gap*k-.15*std::sqrt(k/inv)*dot(relative,normal));
    if(!magnitude) continue;
    auto force=normal*(magnitude*(b.rigid?1:.5));
    a.force[i]=a.force[i]+force;
    if(!b.rigid) for(int j=0;j<3;++j) b.force[tri[j]]=b.force[tri[j]]-force*w[j];
    ++count;
  }
  return count;
}
}

std::vector<Input3> inputs(Kernel& k,const std::vector<PartResult>& parts,const json& doc) {
  auto& cfg=doc.at("design").at("fea");
  std::vector<Input3> out;
  std::set<std::string> used;
  auto add=[&](std::string id,json options,bool rigid) {
    require(used.insert(id).second,"Duplicate body "+id);
    for(auto& p:parts) if(p.id==id && p.shape) {
      if(!rigid) for(auto& item:doc.at("parts")) if(item.at("id")==id && item.contains("elastic")) {
        auto material=item.at("elastic");
        material.update(options);
        options=material;
      }
      out.push_back({id,k.mesh(p.shape,.05),options,rigid});
      return;
    }
    throw std::invalid_argument("No solid for "+id);
  };
  require(cfg.at("bodies").is_array() && !cfg.at("bodies").empty(),"Specify flexible bodies");
  for(auto& b:cfg.at("bodies")) add(b.at("part"),b,false);
  for(auto& id:cfg.value("stops",json::array())) add(id,json::object(),true);
  return out;
}

Replay simulate(const std::vector<Input3>& input,const json& cfg,const std::atomic<bool>& cancel) {
  Replay out;
  try {
    const double h=cfg.at("pitch"),duration=cfg.at("durationMs").get<double>()*.001,damp=cfg.value("dampingPerSecond",0.);
    int samples=cfg.value("samples",100);
    require(h>0 && duration>0 && damp>=0 && samples>=2 && samples<=500,"Check pitch, duration, damping and samples");
    double dt=duration/(samples-1);
    std::vector<Body> bodies;
    size_t nodes=0;
    for(const auto& item:input) {
      if(cancel) throw std::runtime_error("Cancelled");
      bodies.push_back(meshBody(item,h,dt));
      if(!item.rigid) nodes+=bodies.back().x.size();
    }
    require(nodes && nodes*samples<=6000000,"Reduce mesh size or number of saved samples");
    if(cfg.contains("maxStepUs")) dt=std::min(dt,cfg.at("maxStepUs").get<double>()*1e-6);
    require(dt>0 && duration/dt<=2000000 && duration/dt*nodes<5e8,"Reduce study duration or coarsen the mesh");
    out.steps=int(std::ceil(duration/dt));
    out.dt=dt=duration/out.steps;
    std::vector<Tree> trees;
    for(auto& b:bodies) {
      if(!b.rigid) out.bodies.push_back(b.surface);
      trees.emplace_back(b);
    }
    int contacts=0;
    Body* probe=nullptr;
    Vec3 axis;
    size_t node=0;
    double start=0,previous=0;
    std::vector<double> crossings;
    if(cfg.contains("probe")) {
      auto& sensor=cfg.at("probe");
      auto point=xyz(sensor.at("at"));
      axis=normalized(xyz(sensor.at("axis")));
      start=sensor.value("startMs",0.)*.001;
      for(auto& b:bodies) if(!b.rigid && sensor.at("part")==b.surface.id) {
        probe=&b;
        for(size_t i=1;i<b.x.size();++i)
          if(length(b.x[i]-point)<length(b.x[node]-point)) node=i;
      }
      require(probe && length(axis)>.99 && !probe->fixed[node],"Probe must target a free node of a flexible body");
    }
    for(int step=0;step<=out.steps;++step) {
      if(cancel) throw std::runtime_error("Cancelled");
      for(auto& b:bodies) if(!b.rigid) elastic(b,step*dt);
      for(auto& t:trees) t.refit();
      int count=0;
      for(auto& a:bodies) if(!a.rigid)
        for(auto& t:trees) if(&t.b!=&a) count+=interact(a,t,dt);
      contacts=std::max(contacts,count);
      if(probe) {
        double y=dot(probe->x[node]-probe->surface.rest[node],axis);
        if(step*dt>start && previous<0 && y>=0 && y-previous>1e-12)
          crossings.push_back((step-y/(y-previous))*dt);
        previous=y;
      }
      if(step==int(std::round(double(out.samples.size())*out.steps/(samples-1)))) {
        auto& s=out.samples.emplace_back();
        s.ms=step*dt*1000; s.contacts=contacts; contacts=0;
        for(auto& b:bodies) if(!b.rigid) {
          s.points.push_back(b.x); s.stress.push_back(b.stress);
          for(size_t i=0;i<b.x.size();++i) {
            s.peakMPa=std::max(s.peakMPa,b.stress[i]);
            s.maxMove=std::max(s.maxMove,length(b.x[i]-b.surface.rest[i]));
          }
        }
      }
      if(step==out.steps) break;
      for(auto& b:bodies) if(!b.rigid) for(size_t i=0;i<b.x.size();++i) if(!b.fixed[i]) {
        b.v[i]=(b.v[i]+b.force[i]*(dt/b.mass[i]))*(1/(1+damp*dt));
        require(length(b.v[i])*dt<.1*b.pitch,"Too much travel per step, reduce maxStepUs");
        b.x[i]=b.x[i]+b.v[i]*dt;
      }
    }
    if(crossings.size()>=3) {
      out.cycles=int(crossings.size())-1;
      const double period=(crossings.back()-crossings.front())/out.cycles;
      bool regular=period>=8*dt;
      for(size_t i=1;i<crossings.size();++i)
        regular &= std::abs((crossings[i]-crossings[i-1])/period-1)<.1;
      if(regular) out.probeHz=1/period;
    }
  } catch(const std::exception& e) {out.error=e.what();out.samples.clear();}
  return out;
}
}
