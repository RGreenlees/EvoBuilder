#include "navtools.hpp"
#include "renderer.hpp"

#include <DetourCommon.h>
#include <DetourTileCache.h>
#include <Recast.h>
#include <raymath.h>
#include <rlgl.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

namespace evo {
namespace {
constexpr Color ink{230,236,240,255}, muted{157,172,184,255}, accent{108,216,188,255};
constexpr Color surface{43,51,61,255}, divider{61,73,84,255};
constexpr Color startColor{128,25,0,192}, endColor{51,102,0,160}, pathColor{64,16,0,220};
constexpr Color selectedPoly{0,0,0,64};

bool validMesh(const NavigationProfile& p, int index) {
    return index >= 0 && index < static_cast<int>(p.meshes.size());
}

float randomFraction() {
    static std::mt19937 rng(std::random_device{}());
    return std::generate_canonical<float, 24>(rng);
}

Vec3 fromPtr(const float* v) { return {v[0], v[1], v[2]}; }
Vector3 world(const Vec3& p, float lift = 0) {
    return {p[0]/64, (p[1]+lift)/64, p[2]/64};
}
void segment(const Vec3& a, const Vec3& b, Color color, float lift = 0) {
    DrawLine3D(world(a,lift), world(b,lift), color);
}
void ring(const Vec3& p, float lift, float radius, Color color) {
    DrawCircle3D(world(p,lift), radius/64, {1,0,0}, 90, color);
}
Color colored(const ProfileColor& rgb, unsigned char alpha) { return {rgb[0],rgb[1],rgb[2],alpha}; }
Color areaColor(const NavigationProfile& p, int id, unsigned char alpha) {
    for (const auto& area : p.areas)
        if (area.id == id) return colored(area.color,alpha);
    return {0,192,255,alpha};
}
Color flagColor(const NavigationProfile& p, uint32_t mask) {
    for (const auto& flag : p.flags)
        if (flag.mask == mask) return colored(flag.color,220);
    return {192,0,128,192};
}

// Monotone chain on the navigation XZ plane. Recast expects this winding for a positive offset.
std::vector<Vec3> convexHull(std::vector<Vec3> v) {
    auto less = [](const Vec3& a, const Vec3& b) {
        return a[0] != b[0] ? a[0] < b[0] : a[2] < b[2];
    };
    std::sort(v.begin(), v.end(), less);
    v.erase(std::unique(v.begin(),v.end(),[](const Vec3& a,const Vec3& b){
        return a[0] == b[0] && a[2] == b[2];
    }),v.end());
    if (v.size() < 3) return v;
    std::vector<Vec3> hull;
    auto append = [&](const Vec3& p, size_t floor) {
        while (hull.size() >= floor + 2) {
            const auto& a = hull[hull.size()-2];
            const auto& b = hull.back();
            if ((b[0]-a[0])*(p[2]-a[2]) > (b[2]-a[2])*(p[0]-a[0])) break;
            hull.pop_back();
        }
        hull.push_back(p);
    };
    for (const auto& p : v) append(p,0);
    const size_t floor = hull.size()-1;
    for (auto it = v.rbegin()+1; it != v.rend(); ++it) append(*it,floor);
    hull.pop_back();
    return hull;
}

bool inside(const NavVolume& volume, const Vec3& p) {
    if (p[1] < volume.hmin || p[1] > volume.hmax || volume.vertices.size() < 3) return false;
    bool contained = false;
    for (size_t i=0, j=volume.vertices.size()-1; i<volume.vertices.size(); j=i++) {
        const auto& a=volume.vertices[i];
        const auto& b=volume.vertices[j];
        if ((a[2]>p[2]) != (b[2]>p[2]) &&
            p[0] < (b[0]-a[0])*(p[2]-a[2])/(b[2]-a[2])+a[0]) contained = !contained;
    }
    return contained;
}

size_t editCount(Navigation& nav, const NavigationProfile& p, bool hints) {
    size_t total = 0;
    for (int i=0; i<int(p.meshes.size()); ++i)
        total += hints ? nav.edits(i).hints.size() : nav.edits(i).volumes.size();
    return total;
}
}

void NavTools::reset() {
    const bool preference = preferBidirectional;
    *this = NavTools{};
    preferBidirectional = preference;
}

void NavTools::select(NavTool next) {
    if (tool == next) return;
    reset();
    tool = next;
}

void NavTools::sync(Navigation& nav, const NavigationProfile& p, int index) {
    if (!validMesh(p,index)) return;
    dtNavMeshQuery* nextQuery = nav.query(index);
    if (currentMesh != index || nextQuery != currentQuery) {
        points.clear();
        hull.clear();
        linkStart.reset();
        randomPoints.clear();
        notice.clear();
        if (area && std::none_of(p.areas.begin(),p.areas.end(),[&](const auto& a){ return a.id == area; }))
            area = 0;
        if (currentMesh != index && (agent >= int(p.agents.size()) || p.agents[agent].mesh != index)) {
            auto it = std::find_if(p.agents.begin(),p.agents.end(),[&](const auto& a){ return a.mesh == index; });
            agent = int(it - p.agents.begin());
        }
        currentMesh = index;
        currentQuery = nextQuery;
        dirty = true;
    }
    if (tool != NavTool::Test || !dirty) return;
    filter = dtQueryFilter{};
    filter.setExcludeFlags(1u << 31);
    if (agent < int(p.agents.size()) && p.agents[agent].mesh == index) {
        const auto& a = p.agents[agent];
        filter.setIncludeFlags(a.flags);
        for (int i=0; i<DT_MAX_AREAS; ++i) filter.setAreaCost(i,a.costs[i]);
    } else {
        filter.setIncludeFlags(~0u);
        filter.setAreaCost(2,3);
        filter.setAreaCost(3,10);
    }
    startRef = endRef = 0;
    polyCount = cornerCount = 0;
    wallHit = false;
    distance = 0;
    parents.fill(0);
    if (currentQuery) query(*currentQuery,p.meshes[index]);
    dirty = false;
}

void NavTools::query(dtNavMeshQuery& q, const MeshType& type) {
    constexpr float extents[]{2,4,2};
    if (start) q.findNearestPoly(start->data(),extents,&filter,&startRef,nullptr);
    if (end) q.findNearestPoly(end->data(),extents,&filter,&endRef,nullptr);
    if (!startRef) return;
    const auto& s = *start;
    if (mode == Mode::Wall) {
        wallHit = dtStatusSucceed(q.findDistanceToWall(startRef,s.data(),100,&filter,&distance,hitPoint.data(),normal.data()))
                  && distance < 100;
        return;
    }
    if (mode == Mode::Local) {
        distance = type.radius*20;
        q.findLocalNeighbourhood(startRef,s.data(),distance,&filter,polygons.data(),parents.data(),&polyCount,maxPolys);
        return;
    }
    if (!end) return;
    const auto& e = *end;
    if (mode == Mode::Path && endRef) {
        q.findPath(startRef,endRef,s.data(),e.data(),&filter,polygons.data(),&polyCount,maxPolys);
        if (!polyCount) return;
        auto reachableEnd = e;
        if (polygons[polyCount-1] != endRef)
            q.closestPointOnPoly(polygons[polyCount-1],e.data(),reachableEnd.data(),nullptr);
        q.findStraightPath(s.data(),reachableEnd.data(),polygons.data(),polyCount,corners.data(),cornerFlags.data(),
                           cornersOnPoly.data(),&cornerCount,maxPolys,crossings);
    } else if (mode == Mode::Ray) {
        float t = 0;
        if (dtStatusFailed(q.raycast(startRef,s.data(),e.data(),&filter,&t,normal.data(),polygons.data(),&polyCount,maxPolys))) return;
        wallHit = t <= 1;
        dtVlerp(hitPoint.data(),s.data(),e.data(),std::min(t,1.f));
        if (polyCount) q.getPolyHeight(polygons[polyCount-1],hitPoint.data(),&hitPoint[1]);
    } else if (mode == Mode::Circle) {
        distance = std::hypot(e[0]-s[0],e[2]-s[2]);
        q.findPolysAroundCircle(startRef,s.data(),distance,&filter,polygons.data(),parents.data(),nullptr,&polyCount,maxPolys);
    } else if (mode == Mode::Shape) {
        const float nx=(e[2]-s[2])*.25f, nz=(s[0]-e[0])*.25f, h=type.standingHeight*.5f;
        shape = {s[0]+1.2f*nx,s[1]+h,s[2]+1.2f*nz, s[0]-1.3f*nx,s[1]+h,s[2]-1.3f*nz,
                 e[0]-.8f*nx,e[1]+h,e[2]-.8f*nz, e[0]+nx,e[1]+h,e[2]+nz};
        q.findPolysAroundShape(startRef,shape.data(),4,&filter,polygons.data(),parents.data(),nullptr,&polyCount,maxPolys);
    }
}

void NavTools::random(Random action, dtNavMeshQuery& q, const MeshType& type) {
    const bool around = action == Random::End || action == Random::Around;
    const bool batch = action == Random::Anywhere || action == Random::Around;
    if (around && (!start || !startRef)) return;
    if (batch) {
        randomPoints.clear();
        randomAround = around;
    }
    for (int i = 0; i < (batch ? 64 : 1); ++i) {
        dtPolyRef ref = 0;
        Vec3 point{};
        dtStatus status;
        if (!around) status = q.findRandomPoint(&filter,randomFraction,&ref,point.data());
        else if (action == Random::Around && !reachable)
            status = q.findRandomPointAroundCircleIgnoreReachability(startRef,start->data(),type.radius*30,&filter,randomFraction,&ref,point.data());
        else status = q.findRandomPointAroundCircle(startRef,start->data(),type.radius*30,&filter,randomFraction,&ref,point.data());
        if (dtStatusFailed(status)) continue;
        if (batch) randomPoints.push_back(point);
        else {
            (action == Random::Start ? start : end) = point;
            dirty = true;
        }
    }
}

void NavTools::editVolume(const Vec3& hit, bool shift, Navigation& nav, const NavigationProfile& p, int index) {
    auto& volumes = nav.edits(index).volumes;
    if (shift) {
        auto it = std::find_if(volumes.rbegin(),volumes.rend(),[&](const NavVolume& v){ return inside(v,hit); });
        if (it != volumes.rend()) {
            volumes.erase(std::next(it).base());
            notice = "Rebuild to apply volume changes.";
        }
        return;
    }
    if (points.empty() || dtVdistSqr(points.back().data(),hit.data()) >= .2f*.2f) {
        if (points.size() < 12) {
            points.push_back(hit);
            hull=convexHull(points);
        }
        return;
    }
    if (hull.size() >= 3 && editCount(nav,p,false) < 256) {
        auto minPoint = std::min_element(hull.begin(),hull.end(),[](const Vec3& a,const Vec3& b){ return a[1] < b[1]; });
        NavVolume volume;
        volume.hmin = (*minPoint)[1] - descent;
        volume.hmax = volume.hmin + height;
        volume.area = area;
        if (offset > .01f) {
            std::vector<float> vertices;
            for (const auto& v : hull) vertices.insert(vertices.end(),v.begin(),v.end());
            float expanded[12*3];
            int count = rcOffsetPoly(vertices.data(),int(hull.size()),offset,expanded,12);
            if (!count) {
                notice = "Offset exceeds 12 vertices. Reduce it.";
                return;
            }
            for (int i=0;i<count;++i) volume.vertices.push_back(fromPtr(expanded+i*3));
        } else volume.vertices = hull;
        volumes.push_back(std::move(volume));
        notice = "Rebuild to apply volume changes.";
    }
    points.clear();
    hull.clear();
}

void NavTools::click(const Vec3& hit, bool shift, Navigation& nav, const NavigationProfile& p, int index) {
    if (!validMesh(p,index)) return;
    sync(nav,p,index);
    notice.clear();
    if (tool == NavTool::Test) {
        (shift ? end : start) = hit;
        dirty = true;
    } else if (tool == NavTool::Links && nav.cache(index)) {
        if (shift) nav.removeLink(index,hit);
        else if (connection < int(p.connections.size())) {
            if (linkStart) {
                const auto& type = p.connections[connection];
                nav.addLink(index,{*linkStart,hit,8,static_cast<unsigned char>(type.area),type.flags,
                                   type.allowBidirectional && preferBidirectional});
                linkStart.reset();
            } else linkStart = hit;
        }
    } else if (tool == NavTool::Volumes) {
        editVolume(hit,shift,nav,p,index);
    } else if (tool == NavTool::Hints) {
        auto& hints = nav.edits(index).hints;
        if (shift) {
            auto nearest = hints.end();
            float best = 32*32;
            for (auto it=hints.begin(); it!=hints.end(); ++it) {
                float d=dtVdistSqr(hit.data(),it->position.data());
                if (d < best) { best=d; nearest=it; }
            }
            if (nearest != hints.end()) hints.erase(nearest);
        } else if (hintTypes && editCount(nav,p,true) < 1024) hints.push_back({hit,hintTypes});
    }
}

const char* NavTools::help() const {
    if (tool == NavTool::Test) return "Click to set start. Shift-click to set end.";
    if (tool == NavTool::Links) return linkStart ? "Click the navmesh to set the connection end." :
        "Click the navmesh to start a link. Shift-click an endpoint to delete.";
    if (tool == NavTool::Hints) return "Select hint types and click to place. Shift-click to delete.";
    if (tool == NavTool::Volumes) return points.empty() ? "Click to start a shape. Shift-click inside to delete." :
        "Click to add points. Click the last red point again to finish.";
    return "";
}

namespace {
struct Controls {
    Rectangle clip;
    Font font;
    float y;
    Rectangle next(float height) {
        Rectangle r{clip.x+3,y,clip.width-9,height};
        y += height + 3;
        return r;
    }
    void text(const std::string& value, Color color = muted) {
        auto r=next(21);
        DrawTextEx(font,value.c_str(),{r.x+3,r.y+3},15,.4f,color);
    }
    bool active(Rectangle r) const {
        return CheckCollisionPointRec(GetMousePosition(),clip) && CheckCollisionPointRec(GetMousePosition(),r);
    }
    bool row(const std::string& value, bool selected, bool checkbox = true, bool enabled = true) {
        auto r=next(23);
        bool hover=enabled && active(r);
        if (!checkbox || hover) DrawRectangleRec(r,hover ? divider : surface);
        if (checkbox) {
            Rectangle box{r.x+4,r.y+5,12,12};
            DrawRectangleLinesEx(box,1,selected ? accent : muted);
            if (selected) DrawRectangle(int(box.x+3),int(box.y+3),6,6,accent);
        }
        DrawTextEx(font,value.c_str(),{r.x+(checkbox ? 23.f : 7.f),r.y+3},15,.4f,enabled ? ink : muted);
        return hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    }
    bool toggle(const char* label, bool selected, bool enabled) {
        const auto r = next(23);
        const bool hover = enabled && active(r);
        if (hover) {
            DrawRectangleRec(r, divider);
            if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) selected = !selected;
        }
        const Color color = enabled ? accent : muted;
        const int x = int(r.x) + 10, y = int(r.y) + 11;
        DrawCircleLines(x, y, 6, color);
        if (selected) DrawCircle(x, y, 3, color);
        DrawTextEx(font,label,{r.x + 23,r.y + 3},15,.4f,enabled ? ink : muted);
        return selected;
    }
    void slider(const char* name, float& value, float lo, float hi) {
        auto r=next(36);
        if (active(r) && IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
            float fraction = std::clamp((GetMouseX()-r.x-4)/(r.width-8),0.f,1.f);
            value = std::round((lo+(hi-lo)*fraction)*10)/10;
        }
        char buffer[64];
        std::snprintf(buffer,sizeof buffer,"%s   %.1f",name,double(value));
        DrawTextEx(font,buffer,{r.x+3,r.y},15,.4f,ink);
        float w = r.width-8, x = r.x+4, thumb = x+w*(value-lo)/(hi-lo);
        DrawRectangle(int(x),int(r.y+25),int(w),3,divider);
        DrawRectangle(int(x),int(r.y+25),int(thumb-x),3,accent);
        DrawCircle(int(thumb),int(r.y+26),4,accent);
    }
};
}

void NavTools::panel(Rectangle bounds, Font font, Navigation& nav, const NavigationProfile& p, int& index) {
    if (tool == NavTool::None || tool == NavTool::View || !validMesh(p,index) || bounds.height <= 0 || bounds.width < 20) return;
    sync(nav,p,index);
    const float range = std::max(0.f,contentHeight-bounds.height);
    if (CheckCollisionPointRec(GetMousePosition(),bounds))
        scroll = std::clamp(scroll - GetMouseWheelMove()*44,0.f,range);
    else scroll = std::min(scroll,range);
    BeginScissorMode(int(bounds.x),int(bounds.y),int(bounds.width),int(bounds.height));
    Controls ui{bounds,font,bounds.y-scroll};
    if (tool == NavTool::Test) {
        if (!currentQuery) ui.text("Build or load a mesh to test.");
        constexpr std::pair<Mode,const char*> modes[]{
            {Mode::Path,"Straight Path"},{Mode::Wall,"Distance to Wall"},{Mode::Ray,"Raycast"},
            {Mode::Circle,"Find Polys in Circle"},{Mode::Shape,"Find Polys in Shape"},{Mode::Local,"Find Local Neighbourhood"}
        };
        for (auto [value,name] : modes)
            if (ui.row(name,mode==value)) { mode=value; dirty=true; }
        if (mode == Mode::Path) {
            ui.text("Vertices at crossings");
            constexpr std::pair<int,const char*> options[]{
                {0,"None"},{DT_STRAIGHTPATH_AREA_CROSSINGS,"Area"},{DT_STRAIGHTPATH_ALL_CROSSINGS,"All"}
            };
            for (auto [value,name] : options)
                if (ui.row(name,crossings==value)) { crossings=value; dirty=true; }
        }
        ui.y += 4;
        constexpr std::pair<Random,const char*> actions[]{
            {Random::Start,"Set Random Start"},{Random::End,"Set Random End"},
            {Random::Anywhere,"Make Random Points"},{Random::Around,"Make Random Points Around"}
        };
        for (auto [action,name] : actions) {
            bool needsStart = action==Random::End || action==Random::Around;
            if (ui.row(name,false,false,currentQuery && (!needsStart || startRef)))
                random(action,*currentQuery,p.meshes[index]);
        }
        if (ui.row("Only Reachable Points",reachable)) reachable = !reachable;
        ui.text("Profiles");
        for (int i=0;i<int(p.agents.size());++i) {
            const auto& a = p.agents[i];
            if (ui.row(a.name,agent==i,true,validMesh(p,a.mesh))) {
                agent=i;
                index=a.mesh;
                randomPoints.clear();
                dirty=true;
            }
        }
    } else if (tool == NavTool::Links) {
        for (int i=0;i<int(p.connections.size());++i)
            if (ui.row(p.connections[i].name,connection==i)) connection=i;
        ui.y += 5;
        const bool allowed = connection < int(p.connections.size()) && p.connections[connection].allowBidirectional;
        const bool selected = ui.toggle("Bidirectional", allowed && preferBidirectional, allowed);
        if (allowed) preferBidirectional = selected;
        if (auto* cache = nav.cache(index))
            ui.text("Connections   "+std::to_string(cache->getActiveOffMeshCount())+" / "+std::to_string(cache->getOffMeshCount()));
        else ui.text("Build or load a mesh to add links.");
    } else if (tool == NavTool::Volumes) {
        ui.slider("Shape Height",height,.1f,20);
        ui.slider("Shape Descent",descent,.1f,20);
        ui.slider("Poly Offset",offset,0,10);
        ui.text("Area Type");
        if (ui.row("Null",area==0)) area=0;
        for (const auto& a : p.areas)
            if (ui.row(a.name,area==a.id)) area=a.id;
        if (ui.row("Clear Shape",false,false)) { points.clear(); hull.clear(); notice.clear(); }
    } else if (tool == NavTool::Hints) {
        ui.text("Hint Type");
        for (const auto& h : p.hints)
            if (ui.row(h.name,(hintTypes & h.mask)!=0)) hintTypes ^= h.mask;
        ui.text("Hints (all meshes)   "+std::to_string(editCount(nav,p,true))+" / 1024");
    }
    if (!notice.empty()) ui.text(notice);
    contentHeight = ui.y - bounds.y + scroll;
    if (contentHeight > bounds.height) {
        float scale = bounds.height / contentHeight;
        DrawRectangle(int(bounds.x+bounds.width-3),int(bounds.y+scroll*scale),3,
                      std::max(6,int(bounds.height*scale)),accent);
    }
    EndScissorMode();
}

namespace {
void vertex(const float* p, float lift) {
    rlVertex3f(p[0]/64,(p[1]+lift)/64,p[2]/64);
}
void setColor(Color c) { rlColor4ub(c.r,c.g,c.b,c.a); }

const float* detailVertex(const dtMeshTile& tile, const dtPoly& poly, const dtPolyDetail& detail, int index) {
    return index < poly.vertCount ? tile.verts + 3*poly.verts[index] :
        tile.detailVerts + 3*(detail.vertBase + index - poly.vertCount);
}

void emitDetail(const dtMeshTile& tile, const dtPoly& poly, Color c, float lift) {
    if (poly.getType() != DT_POLYTYPE_GROUND) return;
    const auto& detail = tile.detailMeshes[&poly-tile.polys];
    setColor(c);
    for (int j=0; j<detail.triCount; ++j) {
        const auto* tri = tile.detailTris + (detail.triBase+j)*4;
        for (int k=0;k<3;++k) vertex(detailVertex(tile,poly,detail,tri[k]),lift);
    }
}

void drawMesh(const dtNavMesh& mesh, const NavigationProfile& p, const dtNavMeshQuery* query) {
    std::array<Color,DT_MAX_AREAS> colors;
    colors.fill({0,192,255,64});
    for (const auto& area : p.areas)
        if (area.id>=0 && area.id<DT_MAX_AREAS) colors[area.id]=colored(area.color,64);
    rlBegin(RL_TRIANGLES);
    for (int i=0; i<mesh.getMaxTiles(); ++i) {
        const auto* tile=mesh.getTile(i);
        if (!tile || !tile->header) continue;
        const auto base=mesh.getPolyRefBase(tile);
        for (int j=0;j<tile->header->polyCount;++j) {
            const auto& poly=tile->polys[j];
            Color c=colors[poly.getArea()];
            if (query && query->isInClosedList(base | dtPolyRef(j))) c={255,196,0,64};
            emitDetail(*tile,poly,c,.3f);
        }
    }
    rlEnd();
    rlBegin(RL_LINES);
    for (int i=0;i<mesh.getMaxTiles();++i) {
        const auto* tile=mesh.getTile(i);
        if (!tile || !tile->header) continue;
        for (int j=0;j<tile->header->polyCount;++j) {
            const auto& poly=tile->polys[j];
            if (poly.getType()!=DT_POLYTYPE_GROUND) continue;
            for (int e=0;e<poly.vertCount;++e) {
                Color c = {0,48,64,static_cast<unsigned char>(poly.neis[e] ? 32 : 220)};
                if (poly.neis[e] & DT_EXT_LINK) {
                    c={0,0,0,48};
                    for (auto k=poly.firstLink; k!=DT_NULL_LINK; k=tile->links[k].next)
                        if (tile->links[k].edge==e) { c={255,255,255,48}; break; }
                }
                setColor(c);
                vertex(tile->verts+3*poly.verts[e],.45f);
                vertex(tile->verts+3*poly.verts[(e+1)%poly.vertCount],.45f);
            }
        }
    }
    rlEnd();
}
void highlight(const dtNavMesh& mesh, dtPolyRef ref, Color c) {
    const dtMeshTile* tile;
    const dtPoly* poly;
    if (ref && dtStatusSucceed(mesh.getTileAndPolyByRef(ref,&tile,&poly))) emitDetail(*tile,*poly,c,.5f);
}
Vec3 centerOf(const dtNavMesh& mesh, dtPolyRef ref) {
    const dtMeshTile* tile;
    const dtPoly* poly;
    Vec3 center{};
    if (dtStatusSucceed(mesh.getTileAndPolyByRef(ref,&tile,&poly))) {
        for (int i=0;i<poly->vertCount;++i)
            dtVadd(center.data(),center.data(),tile->verts+poly->verts[i]*3);
        dtVscale(center.data(),center.data(),1.f/poly->vertCount);
    }
    return center;
}
void arrow(Vector3 head, Vector3 tail, Color color) {
    const auto dir=Vector3Normalize(Vector3Subtract(tail,head));
    Vector3 side = Vector3CrossProduct(dir,{0,1,0});
    if (Vector3LengthSqr(side)<.001f) side={1,0,0};
    else side=Vector3Normalize(side);
    float length = std::min(.17f,Vector3Distance(tail,head)*2);
    const auto mid=Vector3Add(head,Vector3Scale(dir,length));
    for (int sign : {-1,1}) DrawLine3D(head,Vector3Add(mid,Vector3Scale(side,length*.5f*sign)),color);
}
void arc(const Vec3& a, const Vec3& b, Color color, bool arrowStart, bool arrowEnd) {
    float rise=dtVdist(a.data(),b.data())*.25f;
    auto at=[&](float t){
        Vec3 v{};
        dtVlerp(v.data(),a.data(),b.data(),t);
        return world(v,rise*4*t*(1-t)+.5f);
    };
    Vector3 prev=at(0);
    constexpr int steps=16;
    for (int j=1;j<=steps;++j) {
        Vector3 next=at(float(j)/steps);
        DrawLine3D(prev,next,color);
        prev=next;
    }
    if (arrowStart) arrow(at(.05f),at(.12f),color);
    if (arrowEnd) arrow(at(.95f),at(.88f),color);
}
void drawVolume(const std::vector<Vec3>& vertices, float bottom, float top, Color color, bool fill) {
    if (vertices.empty()) return;
    for (size_t i=0;i<vertices.size();++i) {
        auto a=vertices[i], b=vertices[(i+1)%vertices.size()];
        a[1]=b[1]=bottom;
        const auto loA=world(a), loB=world(b);
        const auto hiA=world(a,top-bottom), hiB=world(b,top-bottom);
        if (fill) {
            auto c=color;
            c.a=32;
            DrawTriangle3D(loA,hiA,hiB,c);
            DrawTriangle3D(loA,hiB,loB,c);
            if (i>0 && i+1<vertices.size())
                DrawTriangle3D(world(vertices[0],top-vertices[0][1]),hiB,hiA,c);
        }
        DrawLine3D(loA,loB,color);
        DrawLine3D(hiA,hiB,color);
        DrawLine3D(loA,hiA,color);
    }
}
void drawAgent(const Vec3& v, const MeshType& type, Color color) {
    const float r=type.radius;
    DrawCylinderWiresEx(world(v,.5f),world(v,type.standingHeight),r/64,r/64,12,color);
    ring(v,type.maxStep,r,{0,0,0,96});
    DrawLine3D(world(v,-type.maxStep),world(v,type.maxStep),color);
    DrawLine3D(world({v[0]-r/2,v[1],v[2]},.6f),world({v[0]+r/2,v[1],v[2]},.6f),color);
    DrawLine3D(world({v[0],v[1],v[2]-r/2},.6f),world({v[0],v[1],v[2]+r/2},.6f),color);
}
}

void NavTools::drawTest(const dtNavMesh& mesh, const dtNavMeshQuery& q, const NavigationProfile& p, const MeshType& type) const {
    rlBegin(RL_TRIANGLES);
    for (int i=0;i<polyCount;++i) highlight(mesh,polygons[i],selectedPoly);
    if (mode==Mode::Path || mode==Mode::Wall || mode==Mode::Ray) highlight(mesh,startRef,startColor);
    if (mode==Mode::Path) highlight(mesh,endRef,endColor);
    rlEnd();
    if (mode==Mode::Path) {
        for (int i=0;i<cornerCount;++i) {
            auto pos=fromPtr(corners.data()+3*i);
            Color c=pathColor;
            if (cornerFlags[i]&DT_STRAIGHTPATH_OFFMESH_CONNECTION) {
                unsigned int mask=0;
                if (dtStatusSucceed(mesh.getPolyFlags(cornersOnPoly[i],&mask))) c=flagColor(p,mask);
            }
            if (i+1<cornerCount) segment(pos,fromPtr(corners.data()+3*(i+1)),c,1);
            if (cornerFlags[i]&DT_STRAIGHTPATH_START) c=startColor;
            if (cornerFlags[i]&DT_STRAIGHTPATH_END) c=endColor;
            DrawSphereEx(world(pos,1),.035f,3,6,c);
        }
    } else if (mode==Mode::Ray && startRef && end && polyCount) {
        segment(*start,hitPoint,wallHit ? pathColor : RAYWHITE,1);
        if (wallHit) {
            auto tip=hitPoint;
            dtVmad(tip.data(),hitPoint.data(),normal.data(),type.radius);
            segment(hitPoint,tip,BLACK,1);
        }
    } else if (mode==Mode::Wall && startRef) {
        ring(*start,type.standingHeight*.5f,distance,pathColor);
        if (wallHit) DrawLine3D(world(hitPoint),world(hitPoint,type.standingHeight),pathColor);
    } else if (startRef && (mode==Mode::Circle || mode==Mode::Local || mode==Mode::Shape)) {
        for (int i=0;i<polyCount;++i) {
            if (parents[i]) arc(centerOf(mesh,parents[i]),centerOf(mesh,polygons[i]),{0,0,0,128},false,true);
            if (mode!=Mode::Local) continue;
            constexpr int maxSegs=DT_VERTS_PER_POLYGON*4;
            float segments[maxSegs*6];
            dtPolyRef refs[maxSegs];
            int count=0;
            q.getPolyWallSegments(polygons[i],&filter,segments,refs,&count,maxSegs);
            for (int j=0;j<count;++j) {
                Vec3 a=fromPtr(segments+6*j), b=fromPtr(segments+6*j+3);
                float t;
                if (dtDistancePtSegSqr2D(start->data(),a.data(),b.data(),t)>distance*distance) continue;
                if (refs[j]) segment(a,b,{255,255,255,50},type.maxStep);
                else {
                    Color c=dtTriArea2D(start->data(),a.data(),b.data())<0 ? Color{96,32,16,192} : Color{192,32,16,192};
                    segment(a,b,c,type.maxStep);
                    Vec3 mid{},tip{},norm{b[2]-a[2],0,a[0]-b[0]};
                    if (dtVlenSqr(norm.data())==0) continue;
                    dtVnormalize(norm.data());
                    dtVlerp(mid.data(),a.data(),b.data(),.5f);
                    dtVmad(tip.data(),mid.data(),norm.data(),type.radius*.5f);
                    segment(mid,tip,c,type.maxStep);
                }
            }
        }
        if (mode==Mode::Shape && end) {
            for (int i=0;i<4;++i) segment(fromPtr(shape.data()+3*i),fromPtr(shape.data()+3*((i+1)%4)),pathColor);
        } else if (mode==Mode::Local || (mode==Mode::Circle && end)) ring(*start,type.standingHeight*.5f,distance,pathColor);
    }
    for (const auto& point : randomPoints) DrawSphereEx(world(point,1),.035f,3,6,{220,32,16,210});
    if (randomAround && !randomPoints.empty() && start) ring(*start,.6f,type.radius*30,{220,32,16,192});
}

std::optional<Vec3> pickNavmeshSurface(Ray ray, const dtNavMesh* mesh) {
    if (!mesh) return {};
    ray.position = Vector3Scale(ray.position, 64);
    RayCollision nearest{};
    const auto point = [](const float* p) { return Vector3{p[0], p[1], p[2]}; };
    for (int i = 0; i < mesh->getMaxTiles(); ++i) {
        const auto* tile = mesh->getTile(i);
        if (!tile || !tile->header) continue;
        for (int j = 0; j < tile->header->polyCount; ++j) {
            const auto& poly = tile->polys[j];
            if (poly.getType() != DT_POLYTYPE_GROUND) continue;
            const auto& detail = tile->detailMeshes[j];
            for (int k = 0; k < detail.triCount; ++k) {
                const auto* tri = tile->detailTris + (detail.triBase + k) * 4;
                const auto a = point(detailVertex(*tile, poly, detail, tri[0]));
                const auto b = point(detailVertex(*tile, poly, detail, tri[1]));
                const auto c = point(detailVertex(*tile, poly, detail, tri[2]));
                const auto hit = hitFrontFace(ray, a, b, c);
                if (hit.hit && (!nearest.hit || hit.distance < nearest.distance)) nearest = hit;
            }
        }
    }
    if (!nearest.hit) return {};
    return Vec3{nearest.point.x, nearest.point.y, nearest.point.z};
}

void NavTools::draw3D(Navigation& nav, const NavigationProfile& p, int index, bool showMesh) {
    if (!validMesh(p,index)) return;
    sync(nav,p,index);
    const auto* mesh=nav.mesh(index);
    const auto& type=p.meshes[index];
    const auto& edits=nav.edits(index);
    rlDrawRenderBatchActive();
    rlDisableDepthMask();
    rlDisableBackfaceCulling();
    if (mesh && showMesh) drawMesh(*mesh,p,tool==NavTool::Test && startRef ? currentQuery : nullptr);
    for (const auto& v : edits.volumes)
        drawVolume(v.vertices,v.hmin,v.hmax,areaColor(p,v.area,220),true);
    if (tool==NavTool::Volumes && !points.empty()) {
        auto min=std::min_element(points.begin(),points.end(),[](const Vec3& a,const Vec3& b){ return a[1]<b[1]; });
        drawVolume(hull,(*min)[1]-descent,(*min)[1]-descent+height,{255,255,255,140},false);
        for (size_t i=0;i<points.size();++i)
            DrawSphereEx(world(points[i],.5f),.04f,4,8,i+1==points.size() ? RED : WHITE);
    } else if (tool==NavTool::Hints) {
        for (const auto& hint : edits.hints)
            DrawCylinder(world(hint.position),16.f/64,16.f/64,32.f/64,16,{255,192,0,192});
    } else if (tool==NavTool::Links || tool==NavTool::View) {
        for (const auto& link : nav.links(index)) {
            ring(link.start,.5f,link.radius,{0,0,0,192});
            ring(link.end,.5f,link.radius,{0,0,0,192});
            arc(link.start,link.end,flagColor(p,link.flags),link.bidirectional,true);
        }
        if (tool==NavTool::Links && linkStart) {
            const auto& pos=*linkStart;
            for (int axis=0;axis<3;++axis) {
                auto a=pos,b=pos;
                a[axis]-=type.radius;
                b[axis]+=type.radius;
                segment(a,b,{0,0,0,220},.5f);
            }
        }
    } else if (tool==NavTool::Test) {
        if (start) drawAgent(*start,type,startColor);
        if (end) drawAgent(*end,type,endColor);
        if (mesh && currentQuery) drawTest(*mesh,*currentQuery,p,type);
    }
    rlDrawRenderBatchActive();
    rlEnableBackfaceCulling();
    rlEnableDepthMask();
}

void NavTools::drawLabels(Camera3D camera, Rectangle viewport, Font font, Navigation& nav, const NavigationProfile& p, int index) {
    if (!validMesh(p,index) || viewport.width<=0 || viewport.height<=0) return;
    BeginScissorMode(int(viewport.x),int(viewport.y),int(viewport.width),int(viewport.height));
    const auto label=[&](const Vec3& pos,const std::string& name,int offset){
        auto point=world(pos);
        if (Vector3DotProduct(Vector3Subtract(camera.target,camera.position),Vector3Subtract(point,camera.position))<=0) return;
        auto projected=GetWorldToScreenEx(point,camera,int(viewport.width),int(viewport.height));
        float width=MeasureTextEx(font,name.c_str(),14,.4f).x;
        Vector2 origin{viewport.x+projected.x-width/2,viewport.y+projected.y+offset};
        DrawRectangle(int(origin.x)-3,int(origin.y)-1,int(width)+6,16,{17,22,27,190});
        DrawTextEx(font,name.c_str(),origin,14,.4f,ink);
    };
    if (tool==NavTool::Test) {
        if (start) label(*start,"Start",8);
        if (end) label(*end,"End",8);
    } else if (tool==NavTool::Links && linkStart) label(*linkStart,"Start",8);
    else if (tool==NavTool::Hints) {
        for (const auto& hint : nav.edits(index).hints) {
            int y=8;
            for (const auto& h : p.hints) {
                if (h.mask & hint.type) { label(hint.position,h.name,y); y+=17; }
            }
        }
    }
    EndScissorMode();
}

}
