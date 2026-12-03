#pragma once

#include "../../MVVCVTK/features/RoiEditing/src/RoiSparseContour.h"
#include "../../MVVCVTK/features/RoiEditing/src/RoiSparseProjectionGeometry.h"

#include <vtkCellArrayIterator.h>
#include <vtkPolyData.h>
#include <vtkPoints.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

// 斜交/近共线输入不再产生伪劈分或伪奇偶翻转：从稀疏边界到 3D 表面均须闭合有效。
inline void TestSparseContourBoundaryRegression() {
    using namespace RoiSparse;
    const auto require = [](bool condition, const char* message) { if (!condition) throw std::runtime_error(message); };
    const auto finite = [](const Point2& point) { return std::isfinite(point[0]) && std::isfinite(point[1]); };
    // 发布曲面按面复制顶点（AddSurface→AddFace），闭合性只能按顶点坐标统计几何边；
    // 选中边界 sheet 面按设计是敞开的，不计入实体闭合性。
    const auto surfaceClosure = [](vtkPolyData* surface, const RoiSparseProjection::SurfaceIndex* index) {
        std::array<std::size_t, 6> result{};   // points, polys, edges, used-once, other, sheet-polys
        if (!surface || !surface->GetPoints()) return result;
        result[0] = std::size_t(surface->GetNumberOfPoints()); result[1] = std::size_t(surface->GetNumberOfPolys());
        const bool classified = index && index->faces.size() == result[1];
        std::map<std::pair<Point, Point>, unsigned> uses;
        vtkSmartPointer<vtkCellArrayIterator> iterator; iterator.TakeReference(surface->GetPolys()->NewIterator());
        std::size_t face = 0;
        for (iterator->GoToFirstCell(); !iterator->IsDoneWithTraversal(); iterator->GoToNextCell(), ++face) {
            vtkIdType count = 0; const vtkIdType* ids = nullptr; iterator->GetCurrentCell(count, ids);
            if (count < 3) return result;
            if (classified && index->faces[face].isSheet) { ++result[5]; continue; }
            std::vector<Point> polygon(static_cast<std::size_t>(count));
            for (vtkIdType i = 0; i < count; ++i) surface->GetPoint(ids[i], polygon[std::size_t(i)].data());
            for (vtkIdType i = 0; i < count; ++i) ++uses[std::minmax(polygon[std::size_t(i)], polygon[std::size_t((i + 1) % count)])];
        }
        result[2] = uses.size();
        for (const auto& use : uses) { if (use.second == 1) ++result[3]; else if (use.second != 2) ++result[4]; }
        return result;
    };
    // 边界与拓扑线非空、点有限，且同一原语得到非空闭合 3D 表面网格。
    const auto pipeline = [&](const RoiPrimitive& primitive, const char* label, bool requireClosed = true) {
        const auto fail = [&](const std::string& stage) { throw std::runtime_error(std::string(label) + " / " + stage); };
        ContourBoundary boundary;
        try { boundary = BuildContourBoundary(primitive); }   // 不得抛 InvalidGeometry
        catch (RoiError error) { fail("boundary threw RoiError=" + std::to_string(static_cast<unsigned>(error))); }
        catch (const std::exception& error) { fail(std::string("boundary threw ") + error.what()); }
        catch (...) { fail("boundary threw non-standard exception"); }
        if (boundary.loops.empty() && boundary.sheets.empty()) fail("empty boundary");
        for (const auto& loop : boundary.loops) { if (loop.size() < 3) fail("short loop"); for (const auto& point : loop) if (!finite(point)) fail("nonfinite loop point"); }
        const auto topology = PrepareContour(primitive, Domain{});
        if (topology.empty()) fail("empty topology");
        for (const auto& edge : topology) if (!(edge.count >= 1 && edge.count <= 2 && finite(Point2{edge.normals[0][0], edge.normals[0][1]}))) fail("bad topology edge");
        const auto geometry = RoiSparseProjection::BuildContourGeometry(primitive, Domain{}, {}, {}, {}, {});
        if (!geometry) fail("null geometry");
        if (!geometry->surface) fail("null surface");
        // 自触实体在两个分量共享坐标处出现 4 次使用的几何边，仍属各自闭合；
        // 出现只被一个实体面使用的边才是真正的开放边界。
        const auto closure = surfaceClosure(geometry->surface, geometry->surfaceIndex.get());
        if (requireClosed && (closure[2] == 0 || closure[3] != 0)) fail("open surface points=" + std::to_string(closure[0]) + " polys=" + std::to_string(closure[1]) + " edges=" + std::to_string(closure[2]) + " once=" + std::to_string(closure[3]) + " other=" + std::to_string(closure[4]) + " loops=" + std::to_string(boundary.loops.size()) + " sheets=" + std::to_string(boundary.sheets.size()));
        return boundary;
    };
    // (a) 旋转 30° 的多边形：交点与交叉积带 ~1e-17 的舍入残差。
    const double angle = 0.52359877559829887308, cosine = std::cos(angle), sine = std::sin(angle);
    const auto rotated = [&](double x, double y) { return Point2{cosine * x - sine * y, sine * x + cosine * y}; };
    {
        RoiPrimitive bowtie; bowtie.shape = RoiShape::Contour; bowtie.depth = {-1, 1};
        bowtie.contours = {{{rotated(0, 0), rotated(2, 0), rotated(0, 2), rotated(2, 2)}}};
        const auto boundary = pipeline(bowtie, "oblique bowtie boundary/surface regression");
        require(boundary.loops.size() == 2 && boundary.sheets.empty(), "oblique bowtie did not nodal-split into two lobes");
        const auto crossing = rotated(1, 1); bool found = false;
        for (const auto& loop : boundary.loops) for (const auto& point : loop)
            found = found || (std::abs(point[0] - crossing[0]) <= 1e-12 && std::abs(point[1] - crossing[1]) <= 1e-12);
        require(found, "oblique bowtie crossing vertex drifted beyond 1e-12");
    }
    {
        RoiPrimitive diamonds; diamonds.shape = RoiShape::Contour; diamonds.depth = {-1, 1};
        diamonds.contours = {{{rotated(2, 0), rotated(0, 2), rotated(-2, 0), rotated(0, -2)},
                              {rotated(3, 0), rotated(1, 2), rotated(-1, 0), rotated(1, -2)}}};
        const auto boundary = pipeline(diamonds, "rotated crossing diamonds boundary/surface regression");
        require(boundary.loops.size() == 2 && boundary.sheets.empty(), "rotated crossing diamonds did not yield two XOR crescents");
    }
    // (b) 共线折返重叠子边：同环回折段与其覆盖子边精确重合，须劈分后按偶数重数形成边界片。
    {
        RoiPrimitive fold; fold.shape = RoiShape::Contour; fold.depth = {-1, 1};
        fold.contours = {{{0, 0}, {2, 0}, {1, 0}, {1, 1}, {0, 1}}};
        const auto boundary = pipeline(fold, "retraced sub-edge fold boundary/surface regression");
        require(boundary.loops.size() == 1 && boundary.sheets.size() == 1, "retraced sub-edge fold did not cancel into one loop plus one inclusive sheet");
    }
    // (b) 容差内斜向折返重叠子边：对角线狭缝回折斜 1e-16，端点须按同一顶点容差归并后闭合。
    {
        RoiPrimitive diagonal; diagonal.shape = RoiShape::Contour; diagonal.depth = {-1, 1};
        diagonal.contours = {{{0, 0}, {4, 0}, {4, 4}, {0, 4}, {1, 1}, {1e-16, 4}}};
        const auto boundary = pipeline(diagonal, "sub-tolerance diagonal fold boundary/surface regression");
        require(boundary.loops.size() == 1 && boundary.sheets.empty(), "sub-tolerance diagonal fold did not merge endpoints into its single outer loop");
    }
    // (b) 网格吸附后的近共线重叠环：须与其精确重合对照发布完全一致的边界/表面统计。
    {
        const auto statistics = [&](const RoiPrimitive& primitive) {
            const auto boundary = BuildContourBoundary(primitive);
            require(!PrepareContour(primitive, Domain{}).empty(), "overlap twin topology is empty");
            const auto geometry = RoiSparseProjection::BuildContourGeometry(primitive, Domain{}, {}, {}, {}, {});
            require(geometry && geometry->surface && geometry->surface->GetNumberOfPolys() > 0, "overlap twin surface is empty");
            const auto closure = surfaceClosure(geometry->surface, geometry->surfaceIndex.get());
            // loops, sheets, points, polys, edges, used-once, other, sheetPolys
            return std::array<std::size_t, 8>{boundary.loops.size(), boundary.sheets.size(), closure[0], closure[1], closure[2], closure[3], closure[4], closure[5]};
        };
        RoiPrimitive exact; exact.shape = RoiShape::Contour; exact.depth = {-1, 1};
        exact.contours = {{{0, 0}, {2, 0}, {2, 2}, {0, 2}}, {{1, 0}, {3, 0}, {3, 2}, {1, 2}}};
        RoiPrimitive snapped; snapped.shape = RoiShape::Contour; snapped.depth = {-1, 1};
        snapped.contours = {{{0, 0}, {2, 0}, {2, 2}, {0, 2}}, {{1 + 1e-16, -1e-16}, {3, 1e-16}, {3, 2}, {1, 2}}};
        const auto reference = statistics(exact), perturbed = statistics(snapped);
        require(perturbed == reference, "near-collinear overlap published different boundary/surface statistics than its exact coincident counterpart");
    }
    // (b) 密集吸附锯齿折返：模拟 AdaptivePolygon 网格边缘吸附后的自交/折返。
    {
        RoiPrimitive sawtooth; sawtooth.shape = RoiShape::Contour; sawtooth.depth = {-1, 1};
        const int teeth = 64; std::vector<Point2> ring;
        for (int i = 0; i <= teeth; ++i) ring.push_back({i * .25, (i % 2) ? 1e-16 : -1e-16});
        ring.push_back({teeth * .25, 1.}); ring.push_back({0., 1.});
        sawtooth.contours = {ring};
        const auto boundary = pipeline(sawtooth, "snapped sawtooth boundary/surface regression");
        require(boundary.loops.size() == 1 && boundary.sheets.empty(), "snapped sawtooth changed its single inclusive loop");
    }
    // (b) 共线但不重叠的分离段：不得被投影到对方 [0,1] 而误劈/误连。
    {
        RoiPrimitive separated; separated.shape = RoiShape::Contour; separated.depth = {-1, 1};
        separated.contours = {{{0, 0}, {1, 0}, {1, 1}, {0, 1}}, {{2, 0}, {3, 0}, {3, 1}, {2, 1}}};
        const auto boundary = pipeline(separated, "separated collinear edges boundary/surface regression");
        require(boundary.loops.size() == 2 && boundary.sheets.empty(), "separated collinear edges were merged by tolerance projection");
        require(PrepareContour(separated, Domain{}).size() == 24, "separated collinear edges gained or lost sparse boundary edges");
    }
}

inline void TestSparseGeometryFunctions() {
    using namespace RoiSparse;
    const auto require = [](bool condition, const char* message) {
        if (!condition) throw std::runtime_error(message);
    };
    const auto near = [](double actual, double expected, double tolerance = 1e-8) {
        return std::abs(actual - expected) <= tolerance;
    };
    const auto pointNear = [&](const Point& actual, const Point& expected, double tolerance = 1e-8) {
        return near(actual[0], expected[0], tolerance) && near(actual[1], expected[1], tolerance) && near(actual[2], expected[2], tolerance);
    };
    const auto identity = [] {
        return Matrix{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    };
    const auto sphere = [] {
        RoiPrimitive p{};
        p.shape = RoiShape::Sphere;
        p.radius = 1;
        return p;
    };
    const Domain unrestricted{};
    // 新形状仍从既有Surface/ClipEdges得到闭合面与稀疏边；内部曲面不伪报源域裁剪。
    {
        Domain source;source.valid=true;source.extent={-10,10,-10,10,-10,10};
        RoiPrimitive cone;cone.shape=RoiShape::Cone;cone.radius=2;cone.height=4;
        RoiPrimitive rounded;rounded.shape=RoiShape::RoundedRectangle;rounded.depth={-1,1};rounded.roundedRectangle=RoiRoundedRectangleParams{{1,1},.5};
        for(const auto& shape:{cone,rounded}){
            bool clipped=true;vtkSmartPointer<vtkPolyData> closed;
            const auto edges=ClipEdges(shape,source,&clipped,{}, {},false,&closed);
            require(!clipped && closed && closed->GetNumberOfPolys()>0 && !edges.empty(),"new sparse primitive lacks its actual closed surface/edges");
            const auto segments=SelectEdges(edges,Camera{{4,3,6},{0,0,-1},false});
            require(!segments.empty(),"new primitive has no sparse visible boundary");
            for(const auto& edge:edges)for(const auto& point:{edge.a,edge.b}){
                if(shape.shape==RoiShape::Cone){
                    const double radius=std::hypot(point[0],point[1]);
                    require(point[2]>=-2-1e-8 && point[2]<=2+1e-8 && radius<=1-point[2]*.5+1e-8,"cone sparse edge was generated as a cylinder");
                }else{const double x=std::max(0.,std::abs(point[0])-.5),y=std::max(0.,std::abs(point[1])-.5);
                    require(std::abs(point[2])<=1+1e-8 && std::hypot(x,y)<=.5+1e-8,"rounded sparse edge escaped its actual rounded domain");}
            }
            auto cropped=source;cropped.extent={-.4,.4,-10,10,-10,10};
            const auto cut=ClipEdges(shape,cropped,&clipped,{}, {},false,&closed);
            require(clipped && !cut.empty(),"new primitive source-domain clipping produced no sparse boundary");
            for(const auto& edge:cut)for(const auto& point:{edge.a,edge.b})require(point[0]>=-.4-1e-8 && point[0]<=.4+1e-8,"new primitive clipping crossed the source plane");
        }
    }


    // 1. Perspective tangent cone and parallel silhouette of a unit sphere.
    {
        Camera camera{};
        camera.eye = {0,0,5};
        auto lines = Primitive(sphere(), unrestricted, camera);
        require(lines.size() >= 128, "perspective sphere is missing its silhouette");
        for (int i = 0; i < 128; ++i) {
            const auto& segment = lines[static_cast<std::size_t>(i)];
            for (const auto& p : {segment.a, segment.b}) {
                require(near(p[2], .2), "perspective sphere silhouette z must be 0.2");
                require(near(p[0]*p[0] + p[1]*p[1], .96), "perspective sphere silhouette radius must be sqrt(0.96)");
                require(near(Dot(p,p), 1), "perspective sphere silhouette point must lie on unit sphere");
            }
        }
        camera.parallel = true;
        camera.direction = {0,0,-1};
        lines = Primitive(sphere(), unrestricted, camera);
        require(lines.size() >= 128, "parallel sphere is missing its silhouette");
        for (int i = 0; i < 128; ++i) {
            const auto& segment = lines[static_cast<std::size_t>(i)];
            for (const auto& p : {segment.a, segment.b}) {
                require(near(p[2], 0), "parallel sphere silhouette z must be zero");
                require(near(p[0]*p[0] + p[1]*p[1], 1), "parallel sphere silhouette radius must be one");
            }
        }
    }

    // 2. Affine ellipsoid with reflection, shear, nonuniform scale, and translation.
    // Its local point is checked against the explicitly derived inverse of this matrix.
    {
        RoiPrimitive p{};
        p.shape = RoiShape::Ellipsoid;
        // x=-2u+v+3, y=2v-1, z=0.5w+2.
        p.localToSource = {-2,1,0,3, 0,2,0,-1, 0,0,.5,2, 0,0,0,1};
        Camera camera{};
        camera.eye = {3,-1,7};
        const auto lines = Primitive(p, unrestricted, camera);
        require(lines.size() >= 128, "ellipsoid is missing its silhouette");
        // Explicit inverse: u=-(x-3)/2+(y+1)/4, v=(y+1)/2, w=2(z-2).
        const Point localEye{0, 0, 10};
        for (int i = 0; i < 128; ++i) {
            for (const auto& world : {lines[static_cast<std::size_t>(i)].a, lines[static_cast<std::size_t>(i)].b}) {
                const Point local{
                    -(world[0]-3)/2 + (world[1]+1)/4,
                    (world[1]+1)/2,
                    2*(world[2]-2)
                };
                require(near(Dot(local,local), 1), "ellipsoid silhouette inverse-mapped point must lie on unit sphere");
                require(near(Dot(local,localEye), 1), "ellipsoid silhouette must satisfy tangent-plane equation");
            }
        }
    }

    // 3. Cylinder side tangencies from the side, and no side lines from its axis.
    {
        RoiPrimitive p{};
        p.shape = RoiShape::Cylinder;
        p.radius = 1;
        p.height = 4;
        Camera camera{};
        camera.eye = {5,0,0};
        const auto lines = Primitive(p, unrestricted, camera);
        require(lines.size() >= 2, "side-view cylinder is missing tangent side lines");
        for (std::size_t i = lines.size()-2; i < lines.size(); ++i) {
            const auto& line = lines[i];
            require(near(line.a[0], .2) && near(line.b[0], .2), "cylinder tangent x must be 0.2");
            require(near(std::abs(line.a[1]), std::sqrt(.96)) && near(std::abs(line.b[1]), std::sqrt(.96)), "cylinder tangent y must be sqrt(0.96)");
            require(near(line.a[1], line.b[1]), "cylinder side line must keep a fixed tangent y");
            require(near(line.a[2], -2) && near(line.b[2], 2), "cylinder side line must span z=-2 to z=2");
        }
        camera.eye = {0,0,5};
        const auto axial = Primitive(p, unrestricted, camera);
        require(axial.size() == 256, "axial cylinder camera must produce only the two 128-segment rims");
    }

    // 4. Domain clipping in index coordinates, including transformed domains.
    {
        Domain d{};
        d.valid = true;
        d.extent = {0,2,0,2,0,2};
        d.indexToSource = identity();
        d.sourceToIndex = identity();
        Point a{-1,1,1}, b{3,1,1};
        require(d.Clip(a,b), "crossing line must clip into domain");
        require(pointNear(a,{0,1,1}) && pointNear(b,{2,1,1}), "clipped line endpoints must match domain boundary");
        a = {-3,1,1}; b = {-1,1,1};
        require(!d.Clip(a,b), "fully external line must be rejected");
        a = {0,0,1}; b = {0,2,1};
        require(d.Clip(a,b) && pointNear(a,{0,0,1}) && pointNear(b,{0,2,1}), "boundary line must remain unchanged");

        // Source = A * index + t, with reflection, rotation, and shear.
        d.indexToSource = {-1,1,0,10, 0,1,0,20, 0,0,1,30, 0,0,0,1};
        // Explicit inverse: ix=-(sx-10)+(sy-20), iy=sy-20, iz=sz-30.
        d.sourceToIndex = {-1,1,0,-10, 0,1,0,-20, 0,0,1,-30, 0,0,0,1};
        a = {12,21,31}; b = {8,21,31};
        require(d.Clip(a,b), "transformed-domain crossing line must clip");
        require(pointNear(a,{11,21,31}) && pointNear(b,{9,21,31}), "transformed clipping must preserve explicit reflected/sheared coordinates");
        a = {10,20,30}; b = {10,21,31};
        require(d.Clip(a,b) && pointNear(a,{10,20,30}) && pointNear(b,{10,21,31}), "transformed boundary segment must remain unchanged");
    }

    // 5. A box emits only its twelve unique edges.
    {
        RoiPrimitive p{};
        p.shape = RoiShape::Box;
        p.localToSource = identity();
        const auto lines = Primitive(p, unrestricted, Camera{});
        require(lines.size() == 12, "box must emit exactly twelve edges");
        for (const auto& line : lines) {
            int differing = 0;
            for (int k = 0; k < 3; ++k) {
                require(near(line.a[k], -1) || near(line.a[k], 1), "box edge endpoint must be a corner coordinate");
                require(near(line.b[k], -1) || near(line.b[k], 1), "box edge endpoint must be a corner coordinate");
                if (!near(line.a[k], line.b[k])) ++differing;
            }
            require(differing == 1, "box output must contain no face diagonal or interior line");
        }
    }

    // 6. Edge selection counts for nonmanifold and normal configurations.
    {
        const auto edge = [](std::array<Point,4> normals, unsigned count) {
            Edge e{};
            e.a = {-1,0,0}; e.b = {1,0,0}; e.normals = normals; e.count = count;
            return e;
        };
        Camera camera{};
        camera.parallel = true;
        camera.direction = {0,0,-1};
        const std::vector<Edge> cases{
            edge({Point{0,0,1}, Point{0,0,1}, Point{0,0,-1}, Point{0,0,-1}}, 4),
            edge({Point{0,0,1}, Point{0,0,1}, Point{0,0,1}, Point{0,0,1}}, 4),
            edge({Point{0,0,1}, Point{0,0,-1}, Point{}, Point{}}, 2)
        };
        const auto selected = SelectEdges(cases, camera);
        require(selected.size() == 2, "four-normal mixed edge and two-sided edge are selected, same-side four-normal edge is not");
    }
    {
        Camera inside{};inside.eye={0,0,0};
        const auto lines=Primitive(sphere(),unrestricted,inside);
        require(lines.size()==256 && std::all_of(lines.begin(),lines.end(),[](const auto& line){return line.rear;}),"camera inside sphere must not invent an exterior tangent circle");
        RoiPrimitive contour;contour.shape=RoiShape::Contour;contour.depth={-1,1};
        contour.localToSource={-2,0,1,10,0,3,.5,20,0,0,1,30,0,0,0,1};
        contour.contours={{{-2,-2},{2,-2},{2,2},{-2,2}},{{-.5,-.5},{.5,-.5},{.5,.5},{-.5,.5}}};
        Camera camera;camera.parallel=true;camera.direction={1,1,-.1};
        const auto topology=PrepareContour(contour,unrestricted);const auto edges=SelectEdges(topology,camera);
        require(edges.size()==24,"contour sparse rings/depth edges changed unexpectedly");
        bool outer=false,hole=false;for(const auto& edge:topology){const auto mid=Map(Inverse(contour.localToSource),Scale(Add(edge.a,edge.b),.5));if(near(mid[1],-2) && near(mid[2],-1)){outer=true;require(!SelectEdges({edge},camera)[0].rear,"affine outer side misclassified");}if(near(mid[1],-.5) && near(mid[2],-1)){hole=true;require(SelectEdges({edge},camera)[0].rear,"same-winding hole outward normal is not parity-correct");}
            if(near(mid[2],1))require(!SelectEdges({edge},camera)[0].rear,"sheared cap used extrusion direction rather than inverse transpose");}
        require(outer && hole,"affine ring references absent");
        const auto vertex=Map(contour.localToSource,{-2,-2,-1});require(pointNear(vertex,{13,13.5,29}),"reflected/sheared endpoint differs from explicit affine reference");
    }
    {
        Domain domain;domain.valid=true;domain.extent={0,2,0,2,0,2};
        for(int axis=0;axis<3;++axis)for(int side=0;side<2;++side)for(double sign:{-1.,1.}){
            RoiPrimitive half;half.shape=RoiShape::HalfSpace;half.origin[axis]=side*2;half.normal={0,0,0};half.normal[axis]=sign;
            const bool contact=(side==1 && sign>0)||(side==0 && sign<0);
            const auto lines=Primitive(half,domain,Camera{});
            require(lines.size()==(contact?4:15),"coincident source face lost a terminal corner or duplicated its boundary");
            if(contact){double length=0;for(const auto& line:lines){int varying=0;for(int k=0;k<3;++k)varying+=!near(line.a[k],line.b[k]);require(varying==1 && near(line.a[axis],side*2) && near(line.b[axis],side*2),"coincident half-space emitted a face diagonal");length+=std::sqrt(Dot(Sub(line.a,line.b),Sub(line.a,line.b)));}require(near(length,8),"coincident source face perimeter is incomplete");}
            half.boundaryPolicy=RoiBoundaryPolicy::CropV1;require(HalfSpaceEmpty(half,domain)==contact,"strict positive-side emptiness differs from its exact boundary policy");if(contact)require(Primitive(half,domain,Camera{}).empty(),"strict contact-only half-space displayed a selected boundary");
        }
        RoiPrimitive half;half.shape=RoiShape::HalfSpace;half.origin={2,2,0};half.normal={1,1,0};auto line=Primitive(half,domain,Camera{});require(line.size()==1 && !line[0].point && pointNear(line[0].a,{2,2,0}) && pointNear(line[0].b,{2,2,2}),"closed half-space through a source edge lost its one-dimensional boundary");
        half.origin={2,2,2};half.normal={1,1,1};line=Primitive(half,domain,Camera{});require(line.size()==1 && line[0].point && pointNear(line[0].a,{2,2,2}) && !HalfSpaceEmpty(half,domain),"closed corner contact was silently classified empty");
    }
    {
        RoiPrimitive p;p.shape=RoiShape::Contour;p.depth={-1,1};p.contours={{{0,0},{2,0},{2,2},{0,2}},{{1,-1},{3,-1},{3,1},{1,1}}};
        const auto boundary=BuildContourBoundary(p);require(boundary.loops.size()==2,"crossing XOR contours did not form two selected components");
        const auto topology=PrepareContour(p,unrestricted);bool left=false,right=false;
        for(const auto& edge:topology){const auto middle=Scale(Add(edge.a,edge.b),.5);if(!near(middle[1],0) || !near(middle[2],-1) || near(edge.a[0],edge.b[0]))continue;
            for(unsigned n=0;n<edge.count;++n)if(std::abs(edge.normals[n][1])>.9){if(middle[0]<1){left=true;require(edge.normals[n][1]<0,"x<1 bottom-edge outward must be -Y");}else{right=true;require(edge.normals[n][1]>0,"x>1 bottom-edge outward must be +Y");}}}
        require(left && right,"crossing point did not split both parity pieces");
        Domain cut;cut.valid=true;cut.extent={0,3,0,2,-1,1};const auto clipped=PrepareContour(p,cut);require(!clipped.empty(),"clipped intersecting contours produced no boundary");
        for(const auto& edge:clipped){for(const auto& point:{edge.a,edge.b})require(point[0]>=-1e-8 && point[0]<=3+1e-8 && point[1]>=-1e-8 && point[1]<=2+1e-8 && std::abs(point[2])<=1+1e-8,"clipped XOR contour escaped its source domain");}
        p.contours={{{0,0},{2,0},{2,2},{0,2}},{{0,0},{2,0},{2,2},{0,2}}};const auto coincident=BuildContourBoundary(p);require(coincident.loops.empty() && coincident.sheets.size()==4,"coincident even rings must retain only selected boundary sheets");require(PrepareContour(p,unrestricted).size()==12,"coincident sheets duplicated physical edges");
        p.contours={{{0,0},{2,0},{2,2},{0,2}},{{1,0},{3,0},{3,2},{1,2}}};const auto overlap=BuildContourBoundary(p);require(overlap.loops.size()==2 && overlap.sheets.size()==2,"collinear overlapping rings lost boundary-inclusive sheets");
        bool cancelled=false;unsigned checks=0;try{PrepareContour(p,unrestricted,[&]{if(++checks==3)throw RoiError::Cancelled;});}catch(RoiError error){cancelled=error==RoiError::Cancelled;}require(cancelled,"contour arrangement ignored worker cancellation checkpoints");
    }

    {
        Domain domain;domain.valid=true;domain.extent={-2,2,-2,2,0,0};RoiPrimitive half;half.shape=RoiShape::HalfSpace;half.origin={-3,0,0};half.normal={1,0,0};const auto plane=Primitive(half,domain,Camera{});require(plane.size()==4,"planar source HalfSpace duplicated physical edges");domain.extent={-2,2,0,0,0,0};const auto line=Primitive(half,domain,Camera{});require(line.size()==1,"line source HalfSpace duplicated physical edges");
    }

    TestSparseContourBoundaryRegression();
}


inline void TestSparseContourStageCancellation(){
    using namespace RoiSparse;RoiPrimitive p;p.shape=RoiShape::Contour;p.contours.emplace_back();for(int i=0;i<5000;++i){const double angle=i*6.2831853071795864769/5000;p.contours.back().push_back({std::cos(angle),std::sin(angle)});}
    for(const std::string target:{"segments","intersections","endpoints","split","classify","outgoing","stitch","normal-gap"}){
        auto gate=std::make_shared<TaskInterleaving::Gate>();gate->Arm();TaskInterleaving::ReleaseOnExit release(gate);std::atomic<bool> cancel=false;std::string current;unsigned checks=0;
        auto worker=std::async(std::launch::async,[&]{try{const auto stage=[&](const char* value){current=value;checks=0;};const auto check=[&]{if(current==target && ++checks==(target=="stitch"?3u:2u))gate->Hold();if(cancel.load())throw RoiError::Cancelled;};
            if(target=="normal-gap"){Edge edge;edge.a={0,0,0};edge.b={0,0,1};edge.normals[0]={1,0,0};edge.count=1;UniqueContourEdges(std::vector<Edge>(5000,edge),check,stage);}else BuildContourBoundary(p,check,stage);return false;}catch(RoiError error){return error==RoiError::Cancelled;}});
        if(!gate->WaitEntered())throw std::runtime_error("contour cancellation stage did not reach an internal checkpoint: "+target);cancel.store(true);gate->Release();
        if(worker.wait_for(TaskInterleaving::synchronizationTimeout)!=std::future_status::ready || !worker.get())throw std::runtime_error("contour worker failed to leave cancelled preparation stage: "+target);
    }
}
