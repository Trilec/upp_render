// Native production-renderer pixel qualification. The targets are owned Vulkan
// textures, not a claim about the separate window-system presentation path.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <mmsystem.h> // Native timer declarations used by the installed U++ profiling API.
#include <Ui3DView/Ui3DViewContent.h>
#include <RenderScene/Scene3DSurfels.h>
#include <RenderVulkan/RenderVulkanRhi.h>
#include <RenderVulkan/RenderVulkanTestHooks.h>
#include <plugin/png/png.h>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <limits>

using namespace Upp;

namespace {
int checks=0,failures=0,pixel_checks=0,rendered=0;
int gaussian_pixel_checks=0;
ValueArray gaussian_measurements;
ValueArray gaussian_precision;
ValueArray metric_camera_checks;
String output_folder;
ValueArray failure_messages;

bool Check(bool okay,const String& message)
{
    ++checks;
    if(!okay) { ++failures; failure_messages.Add(message); Cout()<<"FAIL: "<<message<<EOL; }
    return okay;
}
int Encode(double linear)
{
    linear=std::max(0.0,std::min(1.0,linear));
    const double encoded=linear<=.0031308?12.92*linear:1.055*std::pow(linear,1.0/2.4)-.055;
    return (int)std::lround(encoded*255);
}
double Decode(int encoded)
{
    const double value=encoded/255.0;
    return value<=.04045?value/12.92:std::pow((value+.055)/1.055,2.4);
}

std::shared_ptr<const Scene3DTexture> Texture(int r,int g,int b,int a,
    Scene3DTextureColorSpace space=Scene3DTextureColorSpace::Srgb)
{
    String error;
    auto texture=Scene3DTexture::Create(Size(1,1),{(byte)r,(byte)g,(byte)b,(byte)a},space,error);
    Check(bool(texture),"create declared immutable texture: "+error);
    return texture;
}
std::shared_ptr<const Scene3DTexture> Corners()
{
    String error;
    auto texture=Scene3DTexture::Create(Size(2,2),
        {255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,255,255},
        Scene3DTextureColorSpace::Srgb,error);
    Check(bool(texture),"create top-down corner texture: "+error);
    return texture;
}
std::shared_ptr<const Scene3DMesh> Quad(float alpha=1,float uv_offset=0,bool reverse=false)
{
    std::vector<Scene3DVertex> vertices(4);
    const Scene3DVec3 positions[]={{-.9,-.9,0},{.9,-.9,0},{.9,.9,0},{-.9,.9,0}};
    const Pointf uvs[]={{0,0},{1,0},{1,1},{0,1}};
    for(int i=0;i<4;++i) {
        vertices[i].position=positions[i]; vertices[i].normal={0,0,1};
        vertices[i].u=(float)uvs[i].x+uv_offset;
        vertices[i].v=(float)uvs[i].y+uv_offset;
        vertices[i].a=alpha;
    }
    String error;
    const std::vector<uint32> front={0,1,2,0,2,3},back={0,2,1,0,3,2};
    auto mesh=Scene3DMesh::Create(vertices,reverse?back:front,error);
    Check(bool(mesh),"create real indexed quad: "+error);
    return mesh;
}
Scene3DObjectDesc Object(const String& id,std::shared_ptr<const Scene3DMesh> mesh,
                       std::shared_ptr<const Scene3DTexture> texture={})
{
    Scene3DObjectDesc object; object.id=id; object.mesh=mesh;
    object.material.color_texture=texture; object.material.unlit=true;
    return object;
}

class Fixture {
public:
    explicit Fixture(VulkanGpuDevice& device):device(device),state(std::make_shared<Ui3DViewState>())
    {
        state->options.show_grid=state->options.show_axes=state->options.show_selection=false;
        state->options.lighting=false;
        state->options.background=Rgba8(0,0,255,255);
        state->camera.orthographic=true; state->camera.ortho_height=2;
        String error;
        Check(state->camera.SetLookAt({0,0,5},{0,0,0},{0,1,0},error),"set actual camera: "+error);
        content=CreateUi3DViewContent(state);
    }
    ~Fixture()
    {
        content->Close(device);
        for(auto target:targets) device.DestroyTexture(target);
    }
    VulkanGpuDevice& device;
    std::shared_ptr<Ui3DViewState> state;
    std::unique_ptr<GpuSurfaceContent> content;
    Vector<GpuTextureId> targets;
    Vector<byte> pixels;
    GpuFormat current_format=GpuFormat::Unknown;
    GpuTextureId current_target;
    uint64 revision=0;
    Size size=Size(128,128);

    bool SetScene(const std::vector<Scene3DObjectDesc>& objects,
                  const std::vector<Scene3DPanelLight>& lights={},
                  std::optional<Scene3DVec3> world_fill={},
                  std::optional<Scene3DEnvironment> environment={})
    {
        Scene3DSceneDesc desc; desc.revision=++revision; desc.objects=objects;
        desc.panel_lights=lights; desc.world_fill=world_fill; desc.environment=std::move(environment);
        String error; auto scene=Scene3DSnapshot::Create(desc,error);
        if(!Check(bool(scene),"publish immutable material scene: "+error)) return false;
        state->scene=std::move(scene); return true;
    }
    bool Render(GpuFormat format=GpuFormat::RGBA8Srgb,const String& proof=String())
    {
        if(format!=current_format) {
            GpuTextureDesc desc; desc.size=size; desc.format=format;
            desc.usage=GpuTextureUsage_ColorAttachment|GpuTextureUsage_TransferSrc;
            desc.label="Ui3DMaterialTest bounded owned target";
            GpuTextureId target;
            if(!Check(device.CreateTexture(desc,target)==GpuResult::Ok,
                      "create bounded material target: "+device.GetLastError())) return false;
            targets.Add(target); current_target=target; current_format=format;
        }
        GpuFrameInfo frame; frame.color_target=current_target; frame.size=size; frame.color_format=format;
        String error;
        if(!Check(content->Render(device,frame,error),"production view renderer: "+error)) return false;
        ++rendered;
        pixels.Clear();
        if(!Check(device.ReadTexturePixels(current_target,pixels) &&
                  pixels.GetCount()==size.cx*size.cy*4,"read exact owned target pixels")) return false;
        if(!proof.IsEmpty() && !output_folder.IsEmpty()) SaveProof(proof);
        return true;
    }
    bool SubmitOnly()
    {
        if(!Check(current_target.IsValid(),"steady Gaussian target is already allocated")) return false;
        GpuFrameInfo frame; frame.color_target=current_target; frame.size=size; frame.color_format=current_format;
        String error;
        if(!Check(content->Render(device,frame,error),"native steady Gaussian submission: "+error)) return false;
        ++rendered;
        return true;
    }
    Rgba8 Pixel(int x,int y) const
    {
        if(x<0 || y<0 || x>=size.cx || y>=size.cy || pixels.GetCount()!=size.cx*size.cy*4)
            return Rgba8(0,0,0,0);
        const int p=4*(y*size.cx+x);
        const bool bgra=current_format==GpuFormat::BGRA8 || current_format==GpuFormat::BGRA8Srgb;
        return Rgba8(pixels[p+(bgra?2:0)],pixels[p+1],pixels[p+(bgra?0:2)],pixels[p+3]);
    }
    bool PixelIs(int x,int y,int r,int g,int b,const String& message,int tolerance=2)
    {
        ++pixel_checks; const auto pixel=Pixel(x,y);
        const bool okay=std::abs((int)pixel.r-r)<=tolerance &&
                        std::abs((int)pixel.g-g)<=tolerance &&
                        std::abs((int)pixel.b-b)<=tolerance && pixel.a>=253;
        if(!okay) Cout()<<"  pixel("<<x<<","<<y<<")="<<(int)pixel.r<<","<<(int)pixel.g<<","<<(int)pixel.b
                        <<","<<(int)pixel.a<<" expected "<<r<<","<<g<<","<<b<<EOL;
        return Check(okay,message);
    }
    bool Pick(int x,int y,const String& expected)
    {
        Scene3DRay ray;
        if(!Check(state->camera.WorldRay(Pointf(x+.5,y+.5),size,ray),"exact pixel-centre camera ray")) return false;
        const auto hit=state->scene->Pick(ray,state->camera.revision);
        return Check(expected.IsEmpty()?!hit.hit:hit.hit && hit.id==expected,
                     "CPU material pick matches declared visible coverage");
    }
    void SaveProof(const String& name)
    {
        ImageBuffer image(size);
        for(int y=0;y<size.cy;++y) for(int x=0;x<size.cx;++x) {
            const auto p=Pixel(x,y); auto& out=image[y][x];
            out.r=p.r; out.g=p.g; out.b=p.b; out.a=p.a;
        }
        Check(PNGEncoder().SaveFile(AppendFileName(output_folder,name+".png"),Image(image)),
              "save bounded owned-target proof");
    }
};

void TestSurfels(Fixture& fixture)
{
    String error;
    Scene3DSurfel sample;
    sample.position={0,0,.1f};
    sample.normal={0,0,2};
    sample.radius=.55f;
    sample.rgb={1,0,0};
    const auto cloud=Scene3DSurfels::Create({sample},Scene3DSurfelAppearance::CapturedRadiance,error);
    if(!Check(bool(cloud),"validate and retain independent oriented surfel data")) return;
    Check(cloud->Samples().front().normal[2]==1 &&
          std::abs(cloud->Bounds().max.x-.55)<1e-6 &&
          cloud->Bounds().min.z==cloud->Bounds().max.z,
          "surfel normal is normalized and local bounds lie in its plane");
    auto invalid=sample; invalid.normal={0,0,0};
    Check(!Scene3DSurfels::Create({invalid},Scene3DSurfelAppearance::MaterialPbr,error),
          "reject a degenerate surfel normal");
    invalid=sample; invalid.radius=std::numeric_limits<float>::quiet_NaN();
    Check(!Scene3DSurfels::Create({invalid},Scene3DSurfelAppearance::MaterialPbr,error),
          "reject nonfinite surfel radii");

    Scene3DSurfelView view;
    if(!Check(BuildScene3DSurfelView(*cloud,view,error),"derive an opaque metric disk: "+error)) return;
    Check(view.sample_count==1 && view.mesh->GetVertices().size()==8 &&
          view.material.unlit && view.material.alpha_mode==Scene3DAlphaMode::Opaque,
          "captured colour stays unlit in the real depth-writing mesh pass");
    auto shaded=sample; shaded.shading_normal={1,0,1};
    auto shaded_cloud=Scene3DSurfels::Create({shaded},Scene3DSurfelAppearance::MaterialPbr,error);
    Scene3DSurfelView shaded_view;
    if(Check(shaded_cloud && BuildScene3DSurfelView(*shaded_cloud,shaded_view,error),
             "retain a separate normal-map shading normal")) {
        const auto& v=shaded_view.mesh->GetVertices().front();
        Check(v.position.z==double(sample.position[2]) && v.normal.x>.7 && v.normal.z>.7,
              "normal-map detail changes shading without tilting the disk");
    }
    auto patch=Object("surfel",view.mesh);
    patch.material=view.material;
    patch.selection_outline=false;
    auto blue=Object("blue",Quad());
    blue.r=blue.g=0;
    blue.local=Scene3DMatrix::Translation({0,0,-.2});
    if(fixture.SetScene({patch,blue}) && fixture.Render(GpuFormat::RGBA8Srgb,"surfel-occludes-mesh")) {
        fixture.PixelIs(64,64,255,0,0,"opaque surfel occludes the rear blue mesh");
        fixture.PixelIs(93,93,0,0,255,"surfel disk does not fill the corner of its quad footprint");
        fixture.Pick(64,64,"surfel");
        fixture.Pick(93,93,"blue");
    }
    blue.local=Scene3DMatrix::Translation({0,0,.2});
    if(fixture.SetScene({blue,patch}) && fixture.Render(GpuFormat::RGBA8Srgb,"mesh-occludes-surfel")) {
        fixture.PixelIs(64,64,0,0,255,"near blue mesh occludes a rear surfel regardless of submission order");
        fixture.Pick(64,64,"blue");
    }

    sample.rgb={.22f,.18f,.12f};
    sample.roughness=.63f;
    sample.metallic=.2f;
    const auto material=Scene3DSurfels::Create({sample},Scene3DSurfelAppearance::MaterialPbr,error);
    if(!Check(bool(material) && BuildScene3DSurfelView(*material,view,error),
              "derive material surfels with a shared linear ORM texture: "+error)) return;
    patch.mesh=view.mesh; patch.material=view.material;
    fixture.state->options.lighting=true;
    const Scene3DVec3 fill(.05,.05,.05);
    int dark=-1;
    if(fixture.SetScene({patch},{},fill) && fixture.Render(GpuFormat::RGBA8Srgb,"surfel-panel-off"))
        dark=fixture.Pixel(64,64).r;
    Scene3DPanelLight lamp;
    lamp.position={0,0,2};lamp.direction={0,0,-1};lamp.power=45;lamp.spill=0;
    if(fixture.SetScene({patch},{lamp},fill) && fixture.Render(GpuFormat::RGBA8Srgb,"surfel-panel-on")) {
        Check(dark>=0 && fixture.Pixel(64,64).r>dark+15,
              "normal-oriented material surfels respond to native panel illumination");
        fixture.Pick(64,64,"surfel");
    }
    fixture.state->options.lighting=false;
    fixture.state->scene.reset();
}

void TestHdrPanorama(Fixture& fixture)
{
    // The red panorama bands contain >1 scene-linear radiance before resolve.
    // Central columns face -Z. Rotating 180° puts the blue wrap seam there.
    constexpr byte red[4]={224,31,0,130},blue[4]={0,31,224,130};
    std::vector<byte> pixels;
    for(int y=0;y<2;++y) for(int x=0;x<4;++x) {
        const auto& colour=x==0||x==3?blue:red;
        pixels.insert(pixels.end(),colour,colour+4);
    }
    String error;
    Scene3DEnvironment env;
    env.panorama=Scene3DTexture::Create(Size(4,2),pixels,Scene3DTextureColorSpace::Linear,error);
    if(!Check(bool(env.panorama),"create bounded linear RGBE panorama: "+error)) return;
    const auto projected=[](int channel){const auto x=(channel+.5)/64.;return Encode(x/(1.+x));};
    const int strong=projected(224),weak=projected(31),black=projected(0);
    if(fixture.SetScene({},{},{},env)&&fixture.Render(GpuFormat::RGBA8Srgb,"hdr-front"))
        fixture.PixelIs(64,64,strong,weak,black,"RGBE panorama decodes highlights above display white",3);
    env.yaw=3.141592653589793;
    if(fixture.SetScene({},{},{},env)&&fixture.Render(GpuFormat::RGBA8Srgb,"hdr-rotated"))
        fixture.PixelIs(64,64,black,weak,strong,"HDR yaw samples the wrapped seam without losing radiance",3);

    env.yaw=0;
    auto asset=Object("asset",Quad());
    asset.r=asset.g=asset.b=.22f;
    asset.material.unlit=false;
    asset.material.pbr=true;
    fixture.state->options.lighting=true;
    const Scene3DVec3 fill(.02,.02,.02);
    int dark=-1;
    if(fixture.SetScene({asset},{},fill,env)&&fixture.Render(GpuFormat::RGBA8Srgb,"hdr-diffuse-off")) {
        dark=fixture.Pixel(64,64).r;
        fixture.PixelIs(3,3,strong,weak,black,"HDR working pass tone maps the panorama only once",4);
        fixture.Pick(64,64,"asset");
    }
    env.diffuse_irradiance={4,2,1};
    if(fixture.SetScene({asset},{},fill,env)&&fixture.Render(GpuFormat::RGBA8Srgb,"hdr-diffuse-on")) {
        auto colour=fixture.Pixel(64,64);
        Check(dark>=0&&colour.r>dark+35&&colour.r>colour.b+15,
              "native PBR receives linear HDR irradiance above 1 independently of the background");
        fixture.PixelIs(3,3,strong,weak,black,"diffuse environment changes geometry only",4);
    }

    // Keep the panorama, mean, camera and materials fixed. Only yaw changes.
    // The mesh and material surfel see the broad SH lobe. The polished metal
    // has no diffuse response and can change colour only by sampling radiance.
    auto& sh=env.diffuse_sh.emplace();
    sh[0]={3.544908,.709,.3*3.544908};
    sh[2]={1.5,0.,-1.5};
    env.diffuse_irradiance={1.,.2,1.};

    String surfel_error;
    Scene3DSurfel sample;
    sample.position={0.f,0.f,0.f};
    sample.normal={0.f,0.f,1.f};
    sample.radius=.38f;
    sample.rgb={.42f,.42f,.42f};
    sample.roughness=1.f;
    const auto cloud=Scene3DSurfels::Create({sample},Scene3DSurfelAppearance::MaterialPbr,surfel_error);
    Scene3DSurfelView view;
    if(!Check(cloud&&BuildScene3DSurfelView(*cloud,view,surfel_error),"prepare a material surfel HDR witness"))return;
    auto surfel=Object("surfel",view.mesh);
    surfel.material=view.material;
    auto matte=asset;
    matte.material.roughness=1.f;
    matte.local=Scene3DMatrix::Translation({-.65,0,0})*Scene3DMatrix::Scale({.29,.29,.29});
    auto mirror=asset;
    mirror.id="mirror";
    mirror.r=mirror.g=mirror.b=.85f;
    mirror.material.metallic=1.f;
    mirror.material.roughness=.07f;
    mirror.local=Scene3DMatrix::Translation({.65,0,0})*Scene3DMatrix::Scale({.29,.29,.29});
    const auto witness=[&](int x) {const auto p=fixture.Pixel(x,64);return int(p.r)-int(p.b);};
    std::array<int,3> first{};
    if(fixture.SetScene({matte,surfel,mirror},{},fill,env)&&fixture.Render(GpuFormat::RGBA8Srgb,"hdr-surface-yaw-000")) {
        fixture.Pick(22,64,"asset");fixture.Pick(64,64,"surfel");fixture.Pick(105,64,"mirror");
        first={witness(22),witness(64),witness(105)};
    }
    env.yaw=3.141592653589793;
    if(fixture.SetScene({matte,surfel,mirror},{},fill,env)&&fixture.Render(GpuFormat::RGBA8Srgb,"hdr-surface-yaw-180")) {
        Check(first[0]>25&&witness(22)<-12,"HDR yaw changes diffuse colour on a matte mesh at a fixed pixel");
        Check(first[1]>25&&witness(64)<-12,"HDR yaw changes diffuse colour on a material surfel at a fixed pixel");
        Check(first[2]<-25&&witness(105)>25,"HDR yaw moves the reflection on a polished metal mesh");
    }

    fixture.state->options.lighting=false;
    fixture.state->scene.reset();
}

void TestLensGlow(VulkanGpuDevice& device)
{
    Fixture fixture(device);
    fixture.size=Size(1920,1080);
    auto& options=fixture.state->options;
    options.lighting=true;
    options.physical_cast_shadows=false;
    options.physical_room_reflections=false;
    options.physical_ground_bounce=false;
    options.physical_contact_shadows=false;
    options.lens_glow=0;
    options.background=Rgba8(0,0,0,255);
    auto panel=Object("bright panel",Quad());
    panel.material.pbr=true;
    panel.material.unlit=false;
    panel.material.emission={8,3,1};
    panel.local=Scene3DMatrix::Scale({.5,.5,1.});
    if(!fixture.SetScene({panel},{},Scene3DVec3{}) || !fixture.Render()) return;
    Vector<byte> without=clone(fixture.pixels);
    const bool timed=device.SetGpuSubmissionTiming(true)==GpuResult::Ok;
    double median[2]={};
    Vector<byte> interactive;
    for(int mode=0;mode<2;++mode) {
        options.lighting_quality=mode?Ui3DLightingQuality::Final:Ui3DLightingQuality::Interactive;
        options.lens_glow=.045f;
        if(!fixture.Render()) break;
        if(!mode) interactive=clone(fixture.pixels);
        else {
            int interactive_halo=0,final_halo=0,max_difference=0;
            for(int i=0;i<without.GetCount();i+=4) {
                if(without[i]==0) {
                    interactive_halo+=interactive[i]>0;
                    final_halo+=fixture.pixels[i]>0;
                }
                for(int channel=0;channel<3;++channel)
                    max_difference=max(max_difference,abs(int(interactive[i+channel])-int(fixture.pixels[i+channel])));
            }
            Check(interactive_halo>0 && final_halo>0,"both HDR glow quality modes light pixels beyond the bright panel");
            // The reduced filter preserves a soft halo without changing the tone map.
            Check(max_difference<=12,"interactive glow remains within the encoded halo error budget");
            Cout()<<"hdr_glow_interactive_halo_pixels="<<interactive_halo
                  <<" final_halo_pixels="<<final_halo<<" max_rgb_delta="<<max_difference<<EOL;
        }
        std::vector<double> samples;
        for(int i=0;i<7 && timed;++i) {
            if(!fixture.SubmitOnly()) break;
            double ms=0;
            if(device.GetLastGpuSubmissionMilliseconds(ms)) samples.push_back(ms);
        }
        if(!samples.empty()) {
            std::sort(samples.begin(),samples.end());
            median[mode]=samples[samples.size()/2];
        }
    }
    if(timed) device.SetGpuSubmissionTiming(false);
    if(median[0]>0 && median[1]>0)
        Cout()<<"hdr_glow_1080p_gpu_ms_interactive="<<median[0]<<" final="<<median[1]<<EOL;
}

// A repeating two-texel image blends across the seam. These expectations come
// from the pixel-centre ray through the fixed [-.9,.9] orthographic quad, then
// the standard bilinear four-texel weights in linear color space.
Rgba8 RepeatCornerAt(int x,int y)
{
    const double u=((x+.5)/128.0*2.0-.1)/1.8;
    const double v=((y+.5)/128.0*2.0-.1)/1.8; // Top-down source row.
    const double tx=u*2-.5,ty=v*2-.5;
    const int ix=(int)std::floor(tx),iy=(int)std::floor(ty);
    const double fx=tx-ix,fy=ty-iy;
    const int colors[4][3]={{1,0,0},{0,1,0},{0,0,1},{1,1,1}};
    double channels[3]={0,0,0};
    for(int dy=0;dy<2;++dy) for(int dx=0;dx<2;++dx) {
        const int sx=((ix+dx)%2+2)%2,sy=((iy+dy)%2+2)%2;
        const double weight=(dx?fx:1-fx)*(dy?fy:1-fy);
        for(int c=0;c<3;++c) channels[c]+=weight*colors[sy*2+sx][c];
    }
    return Rgba8(Encode(channels[0]),Encode(channels[1]),Encode(channels[2]),255);
}

void TestTextureAndColor(Fixture& fixture)
{
    const auto mesh=Quad();
    const auto corners=Corners();
    Check(fixture.SetScene({Object("corners",mesh,corners)}),"corner scene accepted");
    const GpuFormat formats[]={GpuFormat::RGBA8,GpuFormat::BGRA8,GpuFormat::RGBA8Srgb,GpuFormat::BGRA8Srgb};
    for(int i=0;i<4;++i) if(fixture.Render(formats[i],Format("corners-%d",i))) {
        fixture.PixelIs(20,20,255,0,0,"top-left top-down texture is red");
        fixture.PixelIs(108,20,0,255,0,"top-right top-down texture is green");
        fixture.PixelIs(20,108,0,0,255,"bottom-left V-up texture is blue");
        fixture.PixelIs(108,108,255,255,255,"bottom-right texture is white");
    }
    auto object=Object("srgb",mesh,Texture(128,128,128,255)); object.r=object.g=object.b=.5f;
    fixture.SetScene({object});
    for(auto format:formats) if(fixture.Render(format)) {
        const int expected=Encode(Decode(128)*.5);
        fixture.PixelIs(64,64,expected,expected,expected,"sRGB texture decodes before linear material factor");
    }
    object.material.color_texture=Texture(128,128,128,255,Scene3DTextureColorSpace::Linear);
    fixture.SetScene({object});
    if(fixture.Render()) {
        const int expected=Encode((128.0/255)*.5);
        fixture.PixelIs(64,64,expected,expected,expected,"linear texture is not sRGB-decoded");
    }
    object=Object("repeat",Quad(1,1),corners); object.material.repeat_uv=true;
    fixture.SetScene({object});
    if(fixture.Render()) {
        const auto top_left=RepeatCornerAt(20,20),bottom_right=RepeatCornerAt(108,108);
        fixture.PixelIs(20,20,top_left.r,top_left.g,top_left.b,"repeat blends translated U/V across the top-left seam");
        fixture.PixelIs(108,108,bottom_right.r,bottom_right.g,bottom_right.b,"repeat blends translated U/V across the bottom-right seam");
    }
    object.material.repeat_uv=false; fixture.SetScene({object});
    if(fixture.Render()) fixture.PixelIs(20,108,0,255,0,"clamped U/V samples upper-right source edge");
}

void TestCoverage(Fixture& fixture)
{
    const auto mesh=Quad(0);
    const auto red_zero=Texture(255,0,0,0);
    auto object=Object("opaque",mesh,red_zero); object.a=0; object.opacity=.5f;
    fixture.SetScene({object});
    for(auto format:{GpuFormat::RGBA8,GpuFormat::RGBA8Srgb}) if(fixture.Render(format)) {
        fixture.PixelIs(64,64,Encode(.5),0,Encode(.5),"opaque ignores all material alpha but respects object fade");
        fixture.Pick(64,64,"opaque");
    }
    object.opacity=0; fixture.SetScene({object});
    if(fixture.Render()) { fixture.PixelIs(64,64,0,0,255,"zero object opacity leaves background"); fixture.Pick(64,64,""); }
    object=Object("mask",Quad(),Texture(255,0,0,127)); object.material.alpha_mode=Scene3DAlphaMode::Mask;
    fixture.SetScene({object});
    if(fixture.Render()) { fixture.PixelIs(64,64,0,0,255,"mask below cutoff discards"); fixture.Pick(64,64,""); }
    object.material.color_texture=Texture(255,0,0,128); fixture.SetScene({object});
    if(fixture.Render()) { fixture.PixelIs(64,64,255,0,0,"mask above cutoff resolves full coverage"); fixture.Pick(64,64,"mask"); }
    object.opacity=.5f; fixture.SetScene({object});
    if(fixture.Render()) fixture.PixelIs(64,64,Encode(.5),0,Encode(.5),"mask coverage resolves before object fade");
    object.material.color_texture=red_zero; object.material.alpha_cutoff=0; object.opacity=1;
    fixture.SetScene({object});
    if(fixture.Render()) { fixture.PixelIs(64,64,255,0,0,"zero mask cutoff includes zero material alpha"); fixture.Pick(64,64,"mask"); }

    object=Object("blend",Quad(.5f),Texture(255,0,0,128));
    object.material.alpha_mode=Scene3DAlphaMode::Blend; object.a=.5f; object.opacity=.5f;
    fixture.SetScene({object});
    if(fixture.Render(GpuFormat::BGRA8,"blend-linear")) {
        const double coverage=(128.0/255)*.5*.5*.5;
        fixture.PixelIs(64,64,Encode(coverage),0,Encode(1-coverage),"blend multiplies texture vertex base and independent opacity once");
        fixture.Pick(64,64,"blend");
    }
    object.material.color_texture=red_zero; fixture.SetScene({object});
    if(fixture.Render()) { fixture.PixelIs(64,64,0,0,255,"zero blended coverage leaves depth and color untouched"); fixture.Pick(64,64,""); }

    // Spatial cutouts must not write depth: the red mask's left half is clear.
    String error;
    auto holes=Scene3DTexture::Create(Size(2,1),{255,0,0,0,255,0,0,255},Scene3DTextureColorSpace::Srgb,error);
    Check(bool(holes),"create actual cutout pixels: "+error);
    auto mask=Object("cutout",Quad(),holes); mask.material.alpha_mode=Scene3DAlphaMode::Mask;
    mask.local=Scene3DMatrix::Translation({0,0,.5});
    auto behind=Object("behind",Quad(),Texture(0,255,0,255));
    fixture.SetScene({mask,behind});
    if(fixture.Render(GpuFormat::RGBA8Srgb,"cutout-depth")) {
        fixture.PixelIs(20,64,0,255,0,"mask hole retains rear geometry depth");
        fixture.PixelIs(108,64,255,0,0,"mask solid occludes rear geometry");
        fixture.Pick(20,64,"behind"); fixture.Pick(108,64,"cutout");
    }
}
void TestOrderingAndCull(Fixture& fixture)
{
    const auto mesh=Quad();
    auto front_object=Object("front_object",mesh,Texture(255,0,0,255));
    auto rear_object=Object("rear_object",mesh,Texture(0,255,0,255));
    front_object.material.alpha_mode=rear_object.material.alpha_mode=Scene3DAlphaMode::Blend;
    front_object.opacity=rear_object.opacity=.5f; front_object.local=Scene3DMatrix::Translation({0,0,.5});
    for(bool reverse:{false,true}) {
        fixture.SetScene(reverse?std::vector<Scene3DObjectDesc>{rear_object,front_object}:std::vector<Scene3DObjectDesc>{front_object,rear_object});
        if(fixture.Render()) fixture.PixelIs(64,64,Encode(.5),Encode(.25),Encode(.25),
                                            "transparent surfaces sort far to near independently of descriptor order");
    }
    auto opaque=Object("opaque",mesh,Texture(255,255,0,255));
    opaque.local=Scene3DMatrix::Translation({0,0,.75});
    fixture.SetScene({front_object,opaque,rear_object});
    if(fixture.Render()) fixture.PixelIs(64,64,255,255,0,"transparent surfaces obey opaque depth");

    auto single=Object("single",mesh,Texture(255,0,0,255)); single.material.double_sided=false;
    fixture.SetScene({single});
    if(fixture.Render()) { fixture.PixelIs(64,64,255,0,0,"CCW front face remains visible"); fixture.Pick(64,64,"single"); }
    single.mesh=Quad(1,0,true); fixture.SetScene({single});
    if(fixture.Render()) { fixture.PixelIs(64,64,0,0,255,"single-sided back face is culled"); fixture.Pick(64,64,""); }
    single.material.double_sided=true; fixture.SetScene({single});
    if(fixture.Render()) { fixture.PixelIs(64,64,255,0,0,"double-sided back face remains visible"); fixture.Pick(64,64,"single"); }
}
void TestCameraAndGuides(Fixture& fixture)
{
    fixture.SetScene({Object("rolled",Quad(),Corners())});
    fixture.state->camera.roll=1.57079632679489661923;
    ++fixture.state->camera.revision;
    if(fixture.Render(GpuFormat::RGBA8Srgb,"authored-roll")) {
        fixture.PixelIs(20,20,0,255,0,"camera roll maps original upper-right to upper-left");
        fixture.PixelIs(108,20,255,255,255,"camera roll maps lower-right to upper-right");
        fixture.PixelIs(20,108,255,0,0,"camera roll maps upper-left to lower-left");
        fixture.PixelIs(108,108,0,0,255,"camera roll maps lower-left to lower-right");
    }
    fixture.state->camera.roll=0; fixture.state->camera.gate_aspect=2;
    ++fixture.state->camera.revision;
    fixture.SetScene({});
    auto& options=fixture.state->options; options.show_gate=true;
    options.gate_color=Rgba8(255,0,0,255); options.safe_color=Rgba8(0,255,0,255);
    Ui3DViewGateLayout layout;
    Check(ComputeUi3DViewGateLayout(fixture.state->camera,options,fixture.size,layout) &&
          layout.gate==Rect(0,32,128,96),"wide authored film gate fits centred square viewport");
    if(fixture.Render()) {
        fixture.PixelIs(64,10,0,0,0,"film matte covers viewport overscan");
        fixture.PixelIs(64,64,0,0,255,"film matte preserves authored gate interior");
        fixture.PixelIs(64,32,255,0,0,"film guide uses actual gate boundary");
    }
    options.show_safe=true;
    if(fixture.Render(GpuFormat::RGBA8,"film-safe-guides")) {
        fixture.PixelIs(64,layout.action_safe.top,0,255,0,"action-safe guide at physical gate fraction");
        fixture.PixelIs(64,layout.title_safe.top,0,255,0,"title-safe guide at physical gate fraction");
    }
    options.show_safe=options.show_gate=false; fixture.state->camera.gate_aspect=0;
    ++fixture.state->camera.revision;
}
void TestRetention(Fixture& fixture)
{
    fixture.SetScene({Object("retained",Quad(),Corners())});
    if(!fixture.Render()) return;
    const auto before=fixture.state->stats;
    const auto bytes=fixture.device.GetLiveAllocationBytes();
    for(int i=0;i<5;++i) if(fixture.Render()) fixture.PixelIs(20,20,255,0,0,"retained frame preserves true texture pixels");
    const auto& after=fixture.state->stats;
    Check(after.mesh_uploads==before.mesh_uploads && after.texture_uploads==before.texture_uploads &&
          after.depth_rebuilds==before.depth_rebuilds && after.working_target_rebuilds==before.working_target_rebuilds,
          "unchanged scene and target do not upload or allocate again");
    Check(fixture.device.GetLiveAllocationBytes()==bytes && fixture.device.GetLiveCommandCount()==0,
          "steady-state render releases every command and descriptor allocation");
    Check(after.resident_textures==1 && after.resident_texture_bytes==16,"immutable texture accounting is explicit");
    fixture.SetScene({});
    if(fixture.Render()) Check(fixture.state->stats.resident_textures==0 &&
        fixture.state->stats.resident_texture_bytes==0 && fixture.state->stats.resident_meshes==0,
        "clearing scene releases unused asset geometry and texture resources");
}
void TestGaussianBlendPrecision(Fixture& fixture)
{
    // Distinguish shader geometry/interpolation from the native attachment's
    // blend precision using a uniform indexed mesh at the same analytical alpha.
    const double xx=7.04936,xy=-1.0944512,yy=1.93820736;
    const double near_peak=std::exp(-.5*(yy*.01-2*xy*.006+xx*.0036)/(xx*yy-xy*xy));
    int index=0;
    for(double alpha:{std::exp(-5.0),near_peak}) {
        auto object=Object("blend:precision-reference",Quad(),Texture(255,0,0,255));
        object.opacity=(float)alpha;
        fixture.SetScene({object});
        if(fixture.Render(GpuFormat::RGBA8Srgb,Format("uniform-blend-precision-%d",index))) {
            const auto pixel=fixture.Pixel(64,64);
            const double quantized=std::round(alpha*255)/255;
            ValueMap sample; sample.Add("linear_alpha",alpha);
            sample.Add("red",(int)pixel.r); sample.Add("green",(int)pixel.g); sample.Add("blue",(int)pixel.b);
            sample.Add("ideal_red",Encode(alpha)); sample.Add("ideal_blue",Encode(1-alpha));
            sample.Add("unorm8_factor_red",Encode(quantized)); sample.Add("unorm8_factor_blue",Encode(1-quantized));
            sample.Add("attachment","Actual RGBA8 sRGB color attachment; no intermediate linear UNORM target.");
            gaussian_precision.Add(sample);
            Cout()<<"Uniform blend precision: "<<AsJSON(sample)<<EOL;
        }
        ++index;
    }
}
std::shared_ptr<const Scene3DSplats> GaussianCloud(const std::vector<Scene3DSplat>& points)
{
    String error;
    auto source=Scene3DSplats::Create(points,error);
    Check(bool(source),"create immutable native Gaussian resource: "+error);
    return source;
}
Scene3DObjectDesc GaussianObject(const String& id,std::shared_ptr<const Scene3DSplats> source)
{
    Scene3DObjectDesc object; object.id=id; object.splats=std::move(source);
    return object;
}
Scene3DSplat RedGaussian()
{
    Scene3DSplat point;
    point.covariance[0]=.04; point.covariance[1]=.012; point.covariance[2]=0;
    point.covariance[3]=.01; point.covariance[4]=0; point.covariance[5]=.01;
    point.r=1; point.g=point.b=0; point.a=1;
    return point;
}
void GaussianPixel(Fixture& fixture,int x,int y,double cx,double cy,
                   double xx,double xy,double yy,double peak,double red,double green,double blue,
                   const String& message)
{
    // Independent analytic oracle: each covariance below is derived from a
    // known camera in pixels/metre, not Scene3DProjectSplat or renderer state.
    const double dx=x+.5-cx,dy=y+.5-cy;
    const double q=(yy*dx*dx-2*xy*dx*dy+xx*dy*dy)/(xx*yy-xy*xy);
    double alpha=peak*std::exp(-.5*q);
    if(q>2*std::log(255.0) || alpha<1.0/255) alpha=0;
    ++gaussian_pixel_checks; ++pixel_checks;
    const auto pixel=fixture.Pixel(x,y);
    auto encoded=[&](double factor) {
        return Rgba8(Encode(factor*red),Encode(factor*green),Encode(factor*blue+1-factor),255);
    };
    const auto ideal=encoded(alpha);
    // Vulkan basic blending permits destination-component precision:
    // https://docs.vulkan.org/spec/latest/chapters/framebuffer.html#framebuffer-blending
    // The retained uniform-mesh discriminator observes the same low-alpha
    // result on this device. Keep the two-code-value tolerance unchanged;
    // explicitly evaluate either full precision or an 8-bit blend factor.
    const auto fixed_factor=encoded(std::round(alpha*255)/255);
    auto matches=[&](Rgba8 expected) {
        return std::abs(int(pixel.r)-int(expected.r))<=2 &&
               std::abs(int(pixel.g)-int(expected.g))<=2 &&
               std::abs(int(pixel.b)-int(expected.b))<=2 && pixel.a>=253;
    };
    const bool okay=matches(ideal) || matches(fixed_factor);
    if(!okay) Cout()<<"  Gaussian pixel("<<x<<","<<y<<")="<<(int)pixel.r<<","<<(int)pixel.g<<","<<(int)pixel.b
                    <<" ideal="<<(int)ideal.r<<","<<(int)ideal.g<<","<<(int)ideal.b
                    <<" factor8="<<(int)fixed_factor.r<<","<<(int)fixed_factor.g<<","<<(int)fixed_factor.b<<EOL;
    Check(okay,message);
}
bool SamePixels(const Vector<byte>& a,const Vector<byte>& b)
{
    if(a.GetCount()!=b.GetCount()) return false;
    for(int i=0;i<a.GetCount();++i) if(a[i]!=b[i]) return false;
    return true;
}
void TestGaussianPixels(Fixture& fixture)
{
    auto& camera=fixture.state->camera;
    camera.orthographic=true; camera.ortho_height=2; camera.roll=0; camera.gate_aspect=0;
    camera.fov_y=1.57079632679489661923; camera.near_plane=.1; camera.far_plane=100;
    String error; Check(camera.SetLookAt({0,0,5},{0,0,0},{0,1,0},error),"set analytical Gaussian camera");
    auto point=RedGaussian(); point.g=.2f; point.a=.8f;
    auto object=GaussianObject("density:oblique",GaussianCloud({point}));
    object.r=.5f; object.a=.75f; object.opacity=.5f;
    fixture.SetScene({object});
    for(auto format:{GpuFormat::RGBA8,GpuFormat::BGRA8,GpuFormat::RGBA8Srgb,GpuFormat::BGRA8Srgb})
        if(fixture.Render(format,Format("gaussian-oblique-%d",(int)format))) {
            for(const Point p:{Point(64,64),Point(76,60),Point(52,68),Point(76,76),Point(91,91)})
                GaussianPixel(fixture,p.x,p.y,64,64,164.09,-49.152,41.21,.3,.5,.2,0,
                              "Gaussian oblique density and independent linear RGBA match pixels");
            fixture.PixelIs(91,91,0,0,255,"Gaussian quad corners do not substitute a visible rectangular surface");
        }
    auto parent=Object("density:parent",{});
    parent.local=Scene3DMatrix::Translation({.25,-.125,0})*Scene3DMatrix::Scale({2,3,1});
    object.parent_id=parent.id;
    fixture.SetScene({object,parent});
    if(fixture.Render(GpuFormat::RGBA8Srgb,"gaussian-parent-scale")) {
        for(const Point p:{Point(80,72),Point(96,63),Point(61,84),Point(102,96)})
            GaussianPixel(fixture,p.x,p.y,80,72,655.61,-294.912,368.89,.3,.5,.2,0,
                          "Gaussian parent translation and nonuniform covariance are applied once");
    }
    camera.roll=1.57079632679489661923; ++camera.revision;
    if(fixture.Render(GpuFormat::RGBA8Srgb,"gaussian-parent-roll")) {
        for(const Point p:{Point(72,48),Point(82,64),Point(58,31),Point(95,29)})
            GaussianPixel(fixture,p.x,p.y,72,48,368.89,294.912,655.61,.3,.5,.2,0,
                          "Gaussian actual rolled view rotates centre and covariance together");
    }
    camera.roll=0; ++camera.revision; object.parent_id.Clear();
    point=RedGaussian(); point.position={.5,.2,0};
    point.covariance[1]=.006; point.covariance[2]=.003; point.covariance[4]=.002; point.covariance[5]=.09;
    object=GaussianObject("density:perspective",GaussianCloud({point}));
    camera.orthographic=false; ++camera.revision;
    fixture.SetScene({object});
    // At 128 square, ninety-degree perspective: jx=(12.8,0,1.28),
    // jy=(0,-12.8,-.512). Off-axis depth covariance contributes to all entries.
    if(fixture.Render(GpuFormat::RGBA8Srgb,"gaussian-perspective")) {
        for(const Point p:{Point(70,61),Point(72,60),Point(68,62),Point(75,66)})
            GaussianPixel(fixture,p.x,p.y,70.4,61.44,7.04936,-1.0944512,1.93820736,1,1,0,0,
                          "Gaussian perspective pixels include XZ YZ and depth covariance");
    }
    camera.orthographic=true; ++camera.revision;
    point=RedGaussian(); for(double& covariance:point.covariance) covariance=0;
    fixture.SetScene({GaussianObject("density:zero-covariance",GaussianCloud({point}))});
    if(fixture.Render(GpuFormat::RGBA8Srgb,"gaussian-zero-covariance"))
        for(const Point p:{Point(64,64),Point(65,64),Point(66,64)})
            GaussianPixel(fixture,p.x,p.y,64,64,.25,0,.25,1,1,0,0,
                          "zero source covariance uses the actual quarter-pixel filter");
    point=RedGaussian(); point.covariance[0]=point.covariance[1]=point.covariance[3]=.04;
    point.covariance[2]=point.covariance[4]=point.covariance[5]=0;
    fixture.SetScene({GaussianObject("density:rank-one",GaussianCloud({point}))});
    if(fixture.Render(GpuFormat::RGBA8Srgb,"gaussian-rank-one"))
        for(const Point p:{Point(64,64),Point(68,60),Point(68,68)})
            GaussianPixel(fixture,p.x,p.y,64,64,164.09,-163.84,164.09,1,1,0,0,
                          "rank-one Gaussian keeps its oblique density and filtered minor axis");
    point=RedGaussian(); point.covariance[0]=point.covariance[3]=point.covariance[5]=1e18;
    point.covariance[1]=point.covariance[2]=point.covariance[4]=0;
    fixture.SetScene({GaussianObject("density:large-admitted",GaussianCloud({point}))});
    if(fixture.Render(GpuFormat::RGBA8Srgb,"gaussian-large-covariance")) {
        fixture.PixelIs(64,64,255,0,0,"largest admitted isotropic covariance remains visible at its centre");
        fixture.PixelIs(5,5,255,0,0,"largest admitted covariance retains finite screen density");
    }
}
void TestGaussianDepthAndPicking(Fixture& fixture)
{
    String error; auto& camera=fixture.state->camera;
    camera.orthographic=true; camera.ortho_height=2; camera.roll=0; camera.gate_aspect=0;
    camera.SetLookAt({0,0,5},{0,0,0},{0,1,0},error);
    auto rear=RedGaussian(),front_point=RedGaussian();
    rear.covariance[1]=front_point.covariance[1]=0;
    rear.covariance[3]=front_point.covariance[3]=.04;
    rear.position.z=-.5; rear.r=0; rear.g=1; rear.a=.5f;
    front_point.a=.5f;
    Vector<byte> sorted_pixels;
    for(bool reverse:{false,true}) {
        auto object=GaussianObject("density:sorted",GaussianCloud(reverse?
            std::vector<Scene3DSplat>{front_point,rear}:std::vector<Scene3DSplat>{rear,front_point}));
        fixture.SetScene({object});
        if(fixture.Render(GpuFormat::RGBA8Srgb,reverse?"gaussian-order-reversed":"gaussian-order-forward")) {
            const double alpha=.5*std::exp(-.5*(.5/164.09));
            fixture.PixelIs(64,64,Encode(alpha),Encode(alpha*(1-alpha)),Encode((1-alpha)*(1-alpha)),
                            "Gaussian points sort far-to-near inside one cloud");
            if(!reverse) sorted_pixels=clone(fixture.pixels);
            else Check(SamePixels(sorted_pixels,fixture.pixels),"reversing source point order preserves every differently-depth-sorted pixel");
            const auto hit=fixture.state->scene->PickScreen(Pointf(64.5,64.5),fixture.size,camera);
            Check(hit.hit && hit.id=="density:sorted" && hit.splat==(reverse?0:1),
                  "Gaussian picking returns the original nearest point index after GPU sorting");
        }
    }
    auto object=GaussianObject("density:occluded",GaussianCloud({front_point}));
    auto opaque=Object("opaque:front",Quad(),Texture(255,255,0,255));
    opaque.local=Scene3DMatrix::Translation({0,0,1});
    fixture.SetScene({object,opaque});
    if(fixture.Render(GpuFormat::RGBA8Srgb,"gaussian-opaque-depth")) {
        fixture.PixelIs(64,64,255,255,0,"opaque mesh depth occludes Gaussian fragments");
        Check(fixture.state->scene->PickScreen(Pointf(64.5,64.5),fixture.size,camera).id=="opaque:front",
              "Gaussian screen picking agrees with actual opaque depth pixels");
    }
    object.opacity=0; fixture.SetScene({object});
    if(fixture.Render()) fixture.PixelIs(64,64,0,0,255,"zero object fade removes Gaussian color and allocation demand");
    front_point=RedGaussian(); front_point.position={0,1.25,0}; front_point.covariance[1]=0;
    front_point.covariance[0]=front_point.covariance[3]=.01;
    object=GaussianObject("density:overscan",GaussianCloud({front_point}));
    fixture.SetScene({object});
    camera.gate_aspect=2; ++camera.revision;
    auto& options=fixture.state->options; options.show_gate=true; options.matte_opacity=1;
    if(fixture.Render(GpuFormat::RGBA8Srgb,"gaussian-film-matte")) {
        fixture.PixelIs(64,24,0,0,0,"physical film matte hides the actual Gaussian overscan");
        fixture.PixelIs(64,64,0,0,255,"film gate interior remains unaffected by an outside density");
    }
    Ui3DView view; view.SetRect(0,0,128,128);
    Check(view.SetScene(fixture.state->scene,error) && view.SetCamera(camera,error) &&
          view.SetOptions(options,error),"bind actual reusable view's Gaussian picking state");
    Check(!view.Pick(Pointf(64,24)).hit,"reusable native view rejects a Gaussian hidden by opaque matte");
    options.show_gate=false; Check(view.SetOptions(options,error),"remove view-only film matte");
    const auto hit=view.Pick(Pointf(64,24));
    Check(hit.hit && hit.splat==0 && view.IsCurrentPick(hit),"view-only matte removal exposes the exact Gaussian source identity");
    ++camera.revision; camera.roll=.1;
    Check(view.SetCamera(camera,error) && !view.IsCurrentPick(hit),"changed camera invalidates prior Gaussian view picks");
    camera.roll=0; camera.gate_aspect=0; ++camera.revision;
}
void TestGlobalGaussianOrder(Fixture& fixture)
{
    auto& camera=fixture.state->camera;
    camera.orthographic=true; camera.ortho_height=2; camera.roll=0; camera.gate_aspect=0;
    String error;
    Check(camera.SetLookAt({0,0,5},{0,0,0},{0,1,0},error),"set global Gaussian test camera");
    auto rear_point=RedGaussian(), front_point=rear_point, middle=rear_point;
    for(auto* point : {&rear_point,&front_point,&middle}) {
        point->covariance[1]=0;
        point->covariance[3]=.04;
        point->a=.5f;
    }
    rear_point.position.z=-.75; front_point.position.z=.75;
    front_point.r=.1f; front_point.b=.7f;
    middle.r=0; middle.g=1;
    auto glass=Object("mesh:glass",Quad(),Texture(225,184,70,100));
    glass.material.alpha_mode=Scene3DAlphaMode::Blend;
    glass.local=Scene3DMatrix::Translation({0,0,.25});

    const auto translate=Scene3DMatrix::Translation({0,0,.125});
    auto reference_a=GaussianObject("test:rear_point",GaussianCloud({rear_point}));
    auto reference_b=GaussianObject("test:front_point",GaussianCloud({front_point}));
    reference_a.local=reference_b.local=translate;
    auto other=GaussianObject("test:middle",GaussianCloud({middle}));
    fixture.state->options.gpu_splat_sort=false;
    if(!fixture.SetScene({reference_a,glass,other,reference_b}) || !fixture.Render()) return;
    const Vector<byte> reference=clone(fixture.pixels);
    fixture.state->options.gpu_splat_sort=true;
    for(bool large : {false,true}) {
        std::vector<Scene3DSplat> red={front_point,rear_point};
        if(large) {
            auto off=rear_point;
            off.position={4,5,.25};
            off.covariance[0]=off.covariance[3]=off.covariance[5]=1e-6;
            red.insert(red.end(),300,off);
        }
        auto joined=GaussianObject("density:straddles another cloud and the mesh",GaussianCloud(red));
        joined.local=translate;
        std::vector<Scene3DObjectDesc> scene={joined,glass,other};
        if(!fixture.SetScene(scene) || !fixture.Render(GpuFormat::RGBA8Srgb,
                                                large?"gaussian-global-radix":"gaussian-global-small")) return;
        const auto stats=fixture.state->stats;
        Check(stats.global_splat_order && stats.resident_splat_resources==2 &&
              stats.resident_splat_instances==2 && stats.splats_last_frame==int(red.size()+1),
              "one GPU sequence spans two different Gaussian source buffers");
        Check(SamePixels(reference,fixture.pixels),
              "global points on both sides of another cloud and mesh match the analytic painter order");
        std::reverse(scene.begin(),scene.end());
        if(!fixture.SetScene(scene) || !fixture.Render()) return;
        Check(SamePixels(reference,fixture.pixels) &&
              fixture.state->stats.splat_sort_updates==stats.splat_sort_updates &&
              fixture.state->stats.splat_uploads==stats.splat_uploads,
              "reordering unchanged scene rows keeps global pixels, sort and source residency");
    }

    // An exact depth tie is resolved by stable instance ID and source ordinal.
    rear_point.position.z=front_point.position.z=0;
    auto tie1=GaussianObject("test:a",GaussianCloud({rear_point,front_point}));
    auto tie2=GaussianObject("test:z",GaussianCloud({middle}));
    auto tie_copy=tie1; tie_copy.id="test:b"; tie_copy.local=Scene3DMatrix::Translation({.7,0,0});
    if(!fixture.SetScene({tie2,tie1,tie_copy}) || !fixture.Render()) return;
    const auto tied=clone(fixture.pixels);
    if(!fixture.SetScene({tie_copy,tie1,tie2}) || !fixture.Render()) return;
    Check(SamePixels(tied,fixture.pixels) && fixture.state->stats.resident_splat_resources==2 &&
          fixture.state->stats.resident_splat_instances==3,
          "equal-depth order is deterministic and repeated instances share source rows");
    fixture.SetScene({});
    fixture.Render();
    Check(fixture.state->stats.resident_splat_bytes==0 &&
          fixture.device.GetSharedImmutableBufferBytes()==0,"clearing the scene releases global source and sort buffers");
}
void TestGaussianRetentionAndBudget(Fixture& fixture)
{
    // Preserve the exact retained-byte assertions for the compatibility implementation.
    fixture.state->options.gpu_splat_sort=false;
    auto& camera=fixture.state->camera; String error;
    camera.orthographic=true; camera.ortho_height=2; camera.roll=0; camera.gate_aspect=0;
    camera.SetLookAt({0,0,5},{0,0,0},{0,1,0},error);
    auto point=RedGaussian(); auto source=GaussianCloud({point});
    auto object=GaussianObject("density:retained",source);
    fixture.SetScene({object}); if(!fixture.Render()) return;
    auto baseline=fixture.state->stats;
    const uint64 allocations=fixture.device.GetLiveAllocationBytes();
    Check(baseline.resident_splat_resources==1 && baseline.resident_splat_instances==1 &&
          baseline.resident_splat_bytes==56,"one Gaussian retains a 52-byte source record and one 32-bit ordered reference");
    for(int i=0;i<3;++i) fixture.Render();
    Check(fixture.state->stats.splat_uploads==baseline.splat_uploads &&
          fixture.state->stats.splat_sort_updates==baseline.splat_sort_updates &&
          fixture.device.GetLiveAllocationBytes()==allocations &&
          fixture.device.GetLiveCommandCount()==0,"unchanged Gaussian frames neither upload sort nor leak transient commands");
    camera.target.x+=.2; ++camera.revision; fixture.Render();
    camera.fov_y=1.1; ++camera.revision; fixture.Render();
    camera.roll=.3; ++camera.revision; fixture.Render();
    object.local=Scene3DMatrix::Translation({.3,.1,0}); fixture.SetScene({object}); fixture.Render();
    Check(fixture.state->stats.splat_sort_updates==baseline.splat_sort_updates,
          "camera translation field of view roll and cloud translation do not re-sort local depth");
    camera.yaw+=.2; ++camera.revision; fixture.Render();
    Check(fixture.state->stats.splat_sort_updates==baseline.splat_sort_updates+1 &&
          fixture.state->stats.splat_uploads==baseline.splat_uploads,
          "changed view direction updates only retained Gaussian index order");
    auto second=object; second.id="density:second"; second.local=Scene3DMatrix::Translation({-.3,0,0});
    fixture.SetScene({object,second}); fixture.Render();
    Check(fixture.state->stats.resident_splat_resources==1 && fixture.state->stats.resident_splat_instances==2 &&
          fixture.state->stats.resident_splat_bytes==60,"shared Gaussian source uploads once with separate per-view instance order");
    object.visible=false; second.visible=false; fixture.SetScene({object,second}); fixture.Render();
    Check(fixture.state->stats.resident_splat_resources==0 && fixture.state->stats.resident_splat_instances==0 &&
          fixture.state->stats.resident_splat_bytes==0,"hidden Gaussian instances release GPU buffers while CPU owners remain alive");
    object.visible=true; fixture.SetScene({object}); fixture.Render();
    auto replacement=point; replacement.b=1;
    object.splats=GaussianCloud({replacement}); fixture.SetScene({object}); fixture.Render();
    Check(fixture.state->stats.resident_splat_resources==1 && fixture.state->stats.resident_splat_instances==1 &&
          fixture.state->stats.resident_splat_bytes==56,"replacing a retained source releases the superseded Gaussian allocation");
    fixture.SetScene({}); fixture.Render();
    Check(fixture.state->stats.resident_splat_bytes==0,"deleting Gaussian objects releases all retained cloud allocations");

    // Retain the former workload and qualify the expanded ceiling separately.
    // These are bounded measurements, not a promised interactive frame rate.
    for(const int point_count:{150000,Scene3DMaxSplats}) {
        camera.roll=0; camera.fov_y=1.57079632679489661923;
        camera.SetLookAt({0,0,5},{0,0,0},{0,1,0},error);
        const int columns=point_count==150000?400:1000;
        const int rows=(point_count+columns-1)/columns;
        std::vector<Scene3DSplat> points(point_count);
        for(int i=0;i<point_count;++i) {
            auto& p=points[i];
            p.position={((i%columns)+.5)/columns*1.8-.9,
                        ((i/columns)+.5)/rows*1.8-.9,0};
            p.covariance[0]=p.covariance[3]=p.covariance[5]=1e-6;
            p.r=.7f; p.g=.2f; p.b=.1f; p.a=.03f;
        }
        object=GaussianObject("density:bounded-"+AsString(point_count),GaussianCloud(points));
        const auto start=std::chrono::steady_clock::now();
        if(!fixture.SetScene({object})) return;
        const bool first=fixture.Render(GpuFormat::RGBA8Srgb,"gaussian-"+AsString(point_count));
        const double first_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        if(first) {
            const auto before=fixture.state->stats;
            Check(before.splats_last_frame==point_count && before.splat_draws_last_frame==1 &&
                  before.resident_splat_resources==1 && before.resident_splat_instances==1 &&
                  before.resident_splat_bytes==uint64(point_count)*56,
                  "bounded cloud uses actual Gaussian draws and exact retained buffer bytes");
            double maximum_ms=0; const auto steady_start=std::chrono::steady_clock::now();
            for(int i=0;i<12;++i) {
                const auto frame_start=std::chrono::steady_clock::now();
                fixture.SubmitOnly();
                maximum_ms=std::max(maximum_ms,std::chrono::duration<double,std::milli>(
                    std::chrono::steady_clock::now()-frame_start).count());
            }
            const double steady_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-steady_start).count();
            const auto after=fixture.state->stats;
            Check(after.splat_uploads==before.splat_uploads && after.splat_sort_updates==before.splat_sort_updates &&
                  after.resident_splat_bytes==before.resident_splat_bytes && fixture.device.GetLiveCommandCount()==0,
                  "bounded steady frames retain uploads order and ownership");

            camera.yaw+=.2; ++camera.revision;
            const auto rotation_start=std::chrono::steady_clock::now();
            if(!fixture.SubmitOnly()) return;
            const double rotation_ms=std::chrono::duration<double,std::milli>(
                std::chrono::steady_clock::now()-rotation_start).count();
            const auto rotated=fixture.state->stats;
            Check(rotated.splat_sort_updates==after.splat_sort_updates+1 &&
                  rotated.splat_uploads==after.splat_uploads &&
                  rotated.resident_splat_bytes==before.resident_splat_bytes,
                  "bounded rotation updates the retained depth order without vertex re-upload");

            const Pointf centre(fixture.size.cx*.5,fixture.size.cy*.5);
            const auto pick_start=std::chrono::steady_clock::now();
            const auto hit=fixture.state->scene->PickScreen(centre,fixture.size,camera);
            const double pick_ms=std::chrono::duration<double,std::milli>(
                std::chrono::steady_clock::now()-pick_start).count();
            const auto sample_start=std::chrono::steady_clock::now();
            const auto sample=fixture.state->scene->SampleSplatSurface(centre,8,fixture.size,camera,object.id);
            const double sample_ms=std::chrono::duration<double,std::milli>(
                std::chrono::steady_clock::now()-sample_start).count();
            Check(hit.hit && hit.id==object.id && sample.pick.hit && sample.pick.id==object.id &&
                  sample.support.sample_count==25 && sample.support.support_count>0 &&
                  !sample.support.normal_valid,
                  "expanded working cloud retains native click and bounded patch sampling");

            ValueMap measurement; measurement.Add("points",point_count);
            measurement.Add("retained_bytes",(int64)before.resident_splat_bytes);
            measurement.Add("first_frame_including_publish_readback_ms",first_ms);
            measurement.Add("sort_microseconds",(int64)before.splat_sort_us_last_frame);
            measurement.Add("steady_frames",12); measurement.Add("steady_cpu_submit_total_ms",steady_ms);
            measurement.Add("steady_cpu_submit_max_ms",maximum_ms);
            measurement.Add("rotation_cpu_submit_ms",rotation_ms);
            measurement.Add("rotation_sort_microseconds",(int64)rotated.splat_sort_us_last_frame);
            measurement.Add("screen_pick_ms",pick_ms); measurement.Add("patch_sample_ms",sample_ms);
            measurement.Add("patch_support",sample.support.support_count);
            measurement.Add("timing_scope","Native CPU submission and picking wall time; no separate GPU timestamp or scan-out claim.");
            gaussian_measurements.Add(measurement);
        }
        fixture.SetScene({}); fixture.Render();
        Check(fixture.state->stats.resident_splat_bytes==0 && fixture.state->stats.resident_splat_resources==0 &&
              fixture.state->stats.resident_splat_instances==0,"bounded cloud cleanup releases all source and instance GPU buffers");
    }
}

// Use the same metric target near the origin, at the edge of a 100 km
// normalized model, and translated well away from the world origin.
void TestMetricCamera(VulkanGpuDevice& device)
{
    Fixture fixture(device);
    auto& camera=fixture.state->camera;
    camera.near_plane=.01; camera.far_plane=150000;
    fixture.state->options.view_frustum_culling=true;
    struct Location { const char* name; double tile_x, model_x; };
    const Location locations[]={{"origin",0.,0.},{"terrain edge",49876.54321,0.},
                                {"translated edge",49876.54321,800000000.}};
    constexpr double span=100000, step=.005;
    for(const auto& location : locations) {
        String error;
        std::vector<Scene3DVertex> vertices(4);
        const double left=location.tile_x-.018, right=location.tile_x+.018;
        vertices[0].position={left/span,-.018/span,0};
        vertices[1].position={right/span,-.018/span,0};
        vertices[2].position={right/span,.018/span,0};
        vertices[3].position={left/span,.018/span,0};
        auto mesh=Scene3DMesh::Create(vertices,{0,1,2,0,2,3},error);
        if(!Check(bool(mesh),"create a metric marker in large normalized terrain coordinates: "+error)) return;
        auto marker=Object("metric:marker",mesh);
        marker.r=1; marker.g=marker.b=0;
        marker.local=Scene3DMatrix::Translation({location.model_x,0,0})*Scene3DMatrix::Scale({span,span,span});
        if(!fixture.SetScene({marker})) return;
        const Scene3DVec3 centre(location.model_x+location.tile_x,0,0);
        for(bool ortho : {false,true}) {
            camera.orthographic=ortho;
            camera.ortho_height=.12;
            double previous=0, first_projected=0, last_projected=0;
            double max_error=0, first_rendered=0, last_rendered=0;
            for(int i=0; i<4; ++i) {
                const auto aim=centre+Scene3DVec3(i*step,0,0);
                if(!Check(camera.SetLookAt(aim+Scene3DVec3(0,0,.125),aim,{0,1,0},error),
                          "set metric camera: "+error) || !fixture.Render()) return;
                double sum=0;
                int count=0;
                for(int y=0;y<fixture.size.cy;++y)
                    for(int x=0;x<fixture.size.cx;++x) {
                        const auto pixel=fixture.Pixel(x,y);
                        if(pixel.r>240 && pixel.g<5 && pixel.b<5) { sum+=x+.5; ++count; }
                    }
                if(!Check(count>100,"a metric marker covers actual GPU pixels")) return;
                const double rendered=sum/count;
                Pointf expected;
                double depth;
                if(!Check(camera.Project(centre,fixture.size,expected,depth),"project the same marker in CPU doubles")) return;
                max_error=std::max(max_error,std::abs(rendered-expected.x));
                if(i==0) { first_rendered=rendered; first_projected=expected.x; }
                last_rendered=rendered; last_projected=expected.x;
                Check(i==0 || previous-rendered>4.,"each 5 mm move produces correctly ordered raster motion");
                previous=rendered;
                const auto pick=fixture.state->scene->PickScreen(expected,fixture.size,camera);
                Check(pick.hit && pick.id==marker.id && (pick.world_point-centre).Length()<.000001,
                      "metric picking resolves the same surface at its projected position");
            }
            Check(max_error<=.65,"raster centroid follows double projection within pixel sampling precision");
            metric_camera_checks.Add(ValueMap()("placement",location.name)("orthographic",ortho)
                ("camera_step_metres",step)("maximum_centroid_error_pixels",max_error)
                ("rendered_travel_pixels",first_rendered-last_rendered)
                ("projected_travel_pixels",first_projected-last_projected));
        }
    }

    String error;
    camera.orthographic=false;
    if(!Check(camera.SetLookAt({0,0,0},{0,0,-1},{0,1,0},error),"set far depth camera")) return;
    const auto plate=Quad();
    auto front=Object("metric:front",plate);
    front.r=front.b=0; front.g=1;
    front.local=Scene3DMatrix::Translation({0,0,-100000})*Scene3DMatrix::Scale({10000,10000,1});
    auto rear=front;
    rear.id="metric:rear"; rear.r=1; rear.g=0; rear.local.m[14]-=.02;
    auto point=RedGaussian();
    point.covariance[0]=point.covariance[3]=4000000;
    auto cloud=GaussianObject("metric:behind",GaussianCloud({point}));
    cloud.local=Scene3DMatrix::Translation({0,0,-100000.04});
    auto past=rear;
    past.id="metric:beyond-far";past.local.m[14]=-150001;
    auto too_near=rear;
    too_near.id="metric:before-near";
    too_near.local=Scene3DMatrix::Translation({0,0,-.005})*Scene3DMatrix::Scale({.001,.001,1});
    if(!fixture.SetScene({front,rear,cloud,past,too_near})) return;
    for(bool global : {false,true}) {
        fixture.state->options.gpu_splat_sort=global;
        if(!fixture.Render()) return;
        fixture.PixelIs(64,64,0,255,0,"reverse depth keeps 2 cm layers ordered at 100 km and hides a rear transparent splat");
        Check(fixture.state->stats.mesh_triangles_last_frame==4,
              "authored near and far clips cull outside meshes before submission");
    }
    const auto pick=fixture.state->scene->PickScreen(Pointf(64,64),fixture.size,camera);
    Check(pick.hit && pick.id==front.id && std::abs(pick.distance-100000)<1e-6,
          "metric CPU ray still selects the closest surface at 100 km");
}

// Both native renderers share one authored scene and choose independently.
void TestCharacterLighting(VulkanGpuDevice& device)
{
    Fixture f(device);
    auto& o=f.state->options;
    o.lighting=true;o.lighting_quality=Ui3DLightingQuality::Final;
    o.lens_glow=0;
    Scene3DPanelLight light;
    light.position={1,.8,1.8};light.direction={0,0,-1};light.power=8;light.spill=0;
    auto card=Object("sample",Quad(.5f));
    card.material.pbr=true;card.material.unlit=false;
    card.r=.63f;card.g=.32f;card.b=.19f;
    auto render=[&](Scene3DShading model,Scene3DAlphaMode mode){
        card.material.shading=model;card.material.alpha_mode=mode;
        return f.SetScene({card},{light},Scene3DVec3(.02,.02,.02)) && f.Render();
    };
    if(!render(Scene3DShading::Standard,Scene3DAlphaMode::Opaque))return;
    const auto reference=f.Pixel(64,64);
    for(auto model:{Scene3DShading::Skin,Scene3DShading::Hair,Scene3DShading::Eye}){
        if(!render(model,Scene3DAlphaMode::Opaque))return;
        const auto p=f.Pixel(64,64);
        Check(p.r || p.g || p.b,"lit character material produces nonzero radiance");
        Check(p.r!=reference.r || p.g!=reference.g || p.b!=reference.b,"specialized character response differs from standard");
        if(!f.Render())return;
        const auto q=f.Pixel(64,64);
        Check(p.r==q.r && p.g==q.g && p.b==q.b,"stable repeated character sample");
    }
    const auto front=light;
    light.position={0,0,-1};light.direction={0,0,1};
    card.mesh=Quad(1.f);
    if(!render(Scene3DShading::Skin,Scene3DAlphaMode::Opaque))return;
    const auto thick=f.Pixel(64,64);
    card.mesh=Quad(.05f);
    if(!render(Scene3DShading::Skin,Scene3DAlphaMode::Opaque))return;
    Check(f.Pixel(64,64).r>thick.r,"thin tissue transmits more red under backlight");
    light=front;
    // Blended hair uses a tangent and packed melanin/transmittance data.
    // Make a subpixel ribbon with the same encoding as the vertex shader.
    std::vector<Scene3DVertex> fibre(4);
    for(int i=0;i<4;i++){
        auto& v=fibre[i];
        v.u=i==1 || i==2?1.f:0.f;v.v=510.f+(i>=2?1.f:0.f);
        v.position={.0078125+(v.u-.5)*.0001,i>=2?.7:-.7,0};
        v.normal={0,1,0};v.r=.03f;v.g=v.b=1;v.a=.5f;
    }
    String error;
    card.mesh=Scene3DMesh::Create(fibre,{0,1,2,0,2,3},error);
    if(!Check(bool(card.mesh),"create fibre mesh: "+error) ||
       !render(Scene3DShading::Hair,Scene3DAlphaMode::Blend))return;
    const auto strand=f.Pixel(64,64);
    Check(f.state->stats.blended_draws_last_frame==1 && strand.r>0 && strand.b>0,
          "lit strand has fractional coverage over blue");
    if(f.Render())Check(f.Pixel(64,64).r==strand.r,"stable subpixel strand on redraw");
    for(auto& v:fibre){v.g=v.b=0;v.v=v.v-510.f;}
    card.mesh=Scene3DMesh::Create(fibre,{0,1,2,0,2,3},error);
    if(!render(Scene3DShading::Hair,Scene3DAlphaMode::Blend))return;
    const auto shaded=f.Pixel(64,64);
    Check(shaded.r>0 && shaded.r<strand.r,"occluded hair retains bounded scattered light");
}

void TestEquipmentRays(VulkanGpuDevice& device)
{
    Fixture f(device);
    auto& options=f.state->options;
    options.lighting=true;
    options.lighting_quality=Ui3DLightingQuality::Final;
    options.physical_cast_shadows=options.physical_equipment_direct=true;
    options.background_room_probe=false;
    Scene3DSceneDesc desc;
    desc.room_bounds.Add(Scene3DVec3(-2,-1,-2));
    desc.room_bounds.Add(Scene3DVec3(2,2,2));
    Scene3DPanelLight lamp;
    lamp.position={1,1,1.5};lamp.direction={0,0,-1};lamp.source_radius=.08f;
    desc.panel_lights.push_back(lamp);
    String error;
    Scene3DObjectDesc a;
    a.id="receiver";a.material.pbr=a.material.environment_surface=a.material.contact_caster=true;
    a.mesh=Scene3DMesh::MakeBox({.6,.6,.05},error);
    auto b=a;b.id="blocker";b.local=Scene3DMatrix::Translation({.4,.4,.6});
    desc.objects={a,b};
    auto publish=[&]{
        ++desc.revision;
        f.state->scene=Scene3DSnapshot::Create(desc,error);
        return Check(bool(f.state->scene),"ray fixture snapshot: "+error) && f.Render();
    };
    options.ray_mode=Ui3DRayMode::Software;
    options.lighting_quality=Ui3DLightingQuality::Interactive;
    options.shadow_budget_ms=0;
    if(!publish())return;
    Check(!f.state->stats.software_tree_bytes && !f.state->stats.ray_upload_bytes,
          "coarse interactive lighting skips acceleration work");
    // Compare an isolated blocker with the same blocker in a partial group.
    desc.objects.resize(1);
    if(!publish())return;
    const auto clear=f.Pixel(64,64);
    auto blocker=b;
    blocker.material.environment_surface=blocker.material.contact_caster=false;
    blocker.mesh=Scene3DMesh::MakeBox({.22,.22,.22},error);
    desc.objects.push_back(blocker);
    if(!publish())return;
    const auto single_blocker=f.Pixel(64,64);
    for(int i=0;i<8;i++){
        blocker.id=Format("offset-%d",i);
        blocker.local=Scene3DMatrix::Translation({-1.6+.15*i,-.55,.6});
        desc.objects.push_back(blocker);
    }
    if(!publish())return;
    Check(clear.r>single_blocker.r && f.Pixel(64,64).r==single_blocker.r,
          "coarse groups retain the isolated ninth blocker on the light segment");
    desc.objects={a,b};
    if(!publish())return;
    const auto settled = f.Pixel(64,64);
    auto& motion = f.state->stats;
    options.interaction_render_scale=.5f;
    f.state->camera_dragging=true;
    if(!f.Render())return;
    Check(motion.target_size==f.size && motion.shading_size==Size(64,64),
          "orbit halves internal dimensions and preserves output size");
    const auto centre=f.Pixel(64,64);
    Check(abs(int(centre.r)-settled.r)<12 && abs(int(centre.g)-settled.g)<12 &&
          abs(int(centre.b)-settled.b)<12,"scaled resolve retains the lit centre pixel");
    const auto allocations=motion.working_target_rebuilds;
    if(!f.Render())return;
    Check(allocations==motion.working_target_rebuilds,"steady orbit reuses shading target");
    f.state->camera_dragging=false;
    f.state->wheel_scrolling=true;
    if(!f.Render())return;
    Check(motion.shading_size==Size(64,64),"wheel shares the motion path");
    f.state->wheel_scrolling=false;
    f.state->awaiting_view_detail=true;
    f.state->final_capture=true;
    if(!f.Render())return;
    Check(motion.shading_size==f.size,"capture always shades at output resolution");
    f.state->final_capture=false;
    if(!f.Render())return;
    Check(motion.shading_size==Size(64,64),"external navigation can hold reduced detail");
    f.state->awaiting_view_detail=false;
    if(!f.Render())return;
    Check(motion.shading_size==f.size && f.Pixel(64,64).r==settled.r,
          "settling restores native shading and colour");
    options.lighting_quality=Ui3DLightingQuality::Final;
    f.state->camera_dragging=true;
    if(!f.Render())return;
    Check(motion.shading_size==f.size,"final quality bypasses interaction scaling");
    f.state->camera_dragging=false;
    options.interaction_render_scale=1.f;
    if(!f.Render())return;
    auto& s=f.state->stats;
    Check(!s.hardware_rays && s.software_tree_bytes>0,"forced software equipment BVH");
    options.ray_mode=Ui3DRayMode::Hardware;
    if(!f.Render())return;
    if(device.SupportsRayQueries())
        Check(s.hardware_rays && s.blas_builds==1 && s.blas_reused==1 && s.ray_instances==2,
              "first acceleration build shares the mesh between two instances");
    // Exercise the same history and invalidation policy on devices without RT.
    options.temporal_lighting=true;
    for(int i=0;i<9;i++){
        if(!f.Render())return;
        Check(s.temporal_samples==std::min(8,i+1),"bounded temporal history");
    }
    GpuTextureCapabilities depth_caps;
    const bool sampled_depth=device.GetTextureCapabilities(GpuFormat::D32F,
        GpuTextureUsage_DepthAttachment|GpuTextureUsage_Sampled,depth_caps)==GpuResult::Ok && depth_caps.sampled;
    const auto prior_motion=s.temporal_reprojections;
    f.state->camera.yaw+=.0005;
    if(!f.Render())return;
    Check(s.temporal_reprojections==prior_motion+int(sampled_depth),"slow orbit reprojects lighting");
    f.state->camera.yaw+=.35;
    if(!f.Render())return;
    Check(s.temporal_samples==1,"camera movement rejects old lighting without a revision hint");
    Check(s.temporal_reprojections==prior_motion+int(sampled_depth),"cut rejects history");
    f.state->camera.yaw-=.3505;
    if(!f.Render())return;
    Check(s.temporal_samples==1,"camera return does not resurrect history");
    f.state->final_capture=true;
    if(!f.Render())return;
    Check(s.temporal_samples==8,"final capture completes all samples before readback");
    f.state->final_capture=false;options.temporal_lighting=false;
    options.static_room_lighting=true;
    Scene3DObjectDesc wall=a;
    wall.id="wall";wall.material.contact_caster=false;
    wall.local=Scene3DMatrix::Translation({0,0,-.8});
    desc.objects.insert(desc.objects.begin(),wall);
    if(!publish())return;
    auto builds=s.room_probe_builds,shadows=s.static_shadow_builds;
    desc.objects.back().local=Scene3DMatrix::Translation({-.7,.4,.6});
    if(!publish())return;
    Check(s.room_probe_builds==builds && s.static_shadow_builds==shadows,"equipment movement reuses static lighting");
    desc.panel_lights[0].power*=.5f;
    if(!publish())return;
    Check(s.room_probe_builds==builds+1 && s.static_shadow_builds==shadows,"intensity edit relights without rebuilding depth");
    desc.panel_lights[0].power*=2;
    const auto bounds=desc.room_bounds;
    const auto bounce=options.room_bounce;
    options.room_bounce=Ui3DRoomBounceMode::ProbeGrid;
    desc.room_bounds.Add(Scene3DVec3(17,2,10));
    options.adaptive_probe_density=true;
    if(!publish())return;
    Check(s.room_probes_done==84,"large room uses the bounded dense grid");
    options.adaptive_probe_density=false;
    if(!publish())return;
    Check(s.room_probes_done==24,"density switch invalidates the probe atlas");
    const auto one=f.Pixel(64,64);
    auto away=lamp;away.spill=0;away.direction={0,0,1};away.position={0,0,20};
    desc.panel_lights.assign(95,away);
    desc.panel_lights.push_back(lamp);
    if(!publish())return;
    const auto many=f.Pixel(64,64);
    Check(one.r==many.r && one.g==many.g && one.b==many.b,"light 96 survives clustered culling of 95 back-facing lamps");
    desc.panel_lights={lamp};desc.room_bounds=bounds;options.room_bounce=bounce;
    desc.objects={a,b};options.static_room_lighting=false;
    if(!publish())return;
    if(!device.SupportsRayQueries()){
        Check(!s.hardware_rays && s.software_tree_bytes>0,"unavailable ray queries retain software rendering");
        return;
    }
    Check(s.hardware_rays && s.blas_builds==0 && s.blas_reused==2 && s.ray_instances==2,
          "two instances share one immutable BLAS: "+s.ray_status);
    auto blocked=f.Pixel(64,64);
    options.lighting_debug=Ui3DLightingDebug::HitDistance;
    if(!f.Render())return;
    auto hit=f.Pixel(64,64);
    options.lighting_debug=Ui3DLightingDebug::None;
    if(!f.Render())return;
    Check(!s.blas_builds && !s.ray_upload_bytes,"static frame skips acceleration work");
    desc.objects[1].local=Scene3DMatrix::Translation({-.8,.4,.6});
    if(!publish())return;
    Check(s.tlas_updated && !s.blas_builds,"transform change refits TLAS only");
    Check(f.Pixel(64,64).r>blocked.r,"moving blocker uncovers the receiver");
    options.lighting_debug=Ui3DLightingDebug::HitDistance;
    if(!f.Render())return;
    Check(f.Pixel(64,64).r>hit.r,"closest equipment segment changes from hit to miss");
    options.lighting_debug=Ui3DLightingDebug::None;
    desc.objects.pop_back();
    if(!publish())return;
    Check(s.hardware_rays && !s.tlas_updated && s.ray_instances==1 && !s.blas_builds,
          "removing an instance rebuilds the TLAS without a stale blocker");
}

void TestMeshLod(VulkanGpuDevice& device)
{
    Fixture nearby(device), distant(device);
    auto coarse=Quad();
    if(!coarse) return;
    auto vertices=coarse->GetVertices();
    Scene3DVertex center;
    center.normal={0,0,1}; center.u=center.v=.5f;
    vertices.push_back(center);
    String error;
    auto full=Scene3DMesh::Create(vertices,{0,1,4,1,2,4,2,3,4,3,0,4},error);
    if(!Check(bool(full),"subdivided native mesh LOD fixture: "+error)) return;

    auto object=Object("mesh:adaptive",full,Texture(255,0,0,255));
    object.viewport_coarse_mesh=coarse;
    object.viewport_coarse_max_extent=96;
    if(!nearby.SetScene({object})) return;
    distant.state->scene=nearby.state->scene;
    distant.state->camera.ortho_height=4;
    nearby.state->options.view_frustum_culling=distant.state->options.view_frustum_culling=true;

    if(nearby.Render() && distant.Render()) {
        const auto near_stats=nearby.state->stats;
        const auto far_stats=distant.state->stats;
        Check(near_stats.mesh_triangles_last_frame==4 && near_stats.coarse_mesh_draws_last_frame==0 &&
              far_stats.mesh_triangles_last_frame==2 && far_stats.coarse_mesh_draws_last_frame==1,
              "independent near and far panes submit the full and coarse mesh respectively");
        nearby.PixelIs(64,64,255,0,0,"full mesh keeps its authored texture");
        distant.PixelIs(64,64,255,0,0,"coarse mesh keeps its authored texture");
        distant.Pick(64,64,object.id);
        Check(distant.state->scene->FindObject(object.id)->mesh==full,
              "screen detail selection preserves the full immutable pick surface");
    }
    distant.state->options.wireframe=true;
    if(distant.Render())
        Check(distant.state->stats.coarse_mesh_draws_last_frame==0,
              "wireframe displays full topology regardless of distance");
    distant.state->options.wireframe=false;
    distant.state->camera.target.x=100;
    ++distant.state->camera.revision;
    if(distant.Render())
        Check(distant.state->stats.mesh_triangles_last_frame==0 &&
              distant.state->stats.coarse_mesh_draws_last_frame==0,
              "offscreen mesh is culled before triangle submission");
}

}

GUI_APP_MAIN
{
    bool surfels_only=false,hdr_only=false,glow_only=false;
    for(int i=0;i<CommandLine().GetCount();++i) {
        if(CommandLine()[i]=="--output" && i+1<CommandLine().GetCount()) output_folder=CommandLine()[++i];
        else if(CommandLine()[i]=="--surfels-only") surfels_only=true;
        else if(CommandLine()[i]=="--hdr-only") hdr_only=true;
        else if(CommandLine()[i]=="--glow-only") glow_only=true;
    }
    if(int(surfels_only)+int(hdr_only)+int(glow_only)>1) { SetExitCode(2); return; }
    if(!output_folder.IsEmpty()) Check(RealizeDirectory(output_folder),"create requested proof directory");
    using namespace VulkanTestHooks;
    ClearVulkanRuntimeDeviceDiagnostics();
    HWND window=CreateWindowExW(0,L"STATIC",L"Ui3DMaterialTest owned Vulkan target",WS_POPUP,
                               0,0,128,128,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    VulkanSurfaceSession session;
    if(Check(window!=nullptr,"create bounded hidden native fixture")) {
        GpuNativeWindowDesc native; native.kind=GpuNativeWindowKind::Win32; native.handle=(uintptr_t)window;
        if(Check(session.Open(true,native) && session.IsReady(),"open actual validated Vulkan device")) {
            Check(session.GetReport().validation_available && session.GetReport().debug_utils_available &&
                  GetVulkanRuntimeDeviceDiagnostics().debug_messenger_live_count>0,"validation is actually enabled");
            {
                VulkanGpuDevice device(session);
                if(Check(device.IsReady(),"native GPU device ready")) {
                    if(glow_only) TestLensGlow(device);
                    else {
                        Fixture fixture(device);
                        if(!surfels_only&&!hdr_only) {
                            TestTextureAndColor(fixture); TestCoverage(fixture);
                            TestOrderingAndCull(fixture); TestCameraAndGuides(fixture); TestRetention(fixture);
                            TestGaussianBlendPrecision(fixture);
                            TestGaussianPixels(fixture); TestGaussianDepthAndPicking(fixture);
                            TestGlobalGaussianOrder(fixture); TestGaussianRetentionAndBudget(fixture);
                        }
                        if(!hdr_only) TestSurfels(fixture);
                        if(!surfels_only) TestHdrPanorama(fixture);
                    }
                    if(!surfels_only&&!hdr_only&&!glow_only) {
                        TestCharacterLighting(device);
                        TestEquipmentRays(device);
                        TestMeshLod(device);
                        TestMetricCamera(device);
                    }
                    Check(device.GetLiveBufferCount()==0 && device.GetLiveTextureCount()==0 &&
                          device.GetLiveShaderCount()==0 && device.GetLivePipelineCount()==0 &&
                          device.GetLiveCommandCount()==0,"view Close releases every owned GPU resource");
                }
            }
        }
    }
    session.Close();
    Check(session.GetReport().validation_error_count==0,"zero Vulkan validation errors");
    Check(session.GetReport().validation_warning_count==0,"zero Vulkan validation warnings");
    if(session.GetReport().validation_error_count || session.GetReport().validation_warning_count)
        for(const auto& message:session.GetReport().validation_messages) Cout()<<message<<EOL;
    if(window) DestroyWindow(window);
    const auto live=GetVulkanRuntimeDeviceDiagnostics();
    Check(live.runtime_live_count==0 && live.instance_live_count==0 && live.debug_messenger_live_count==0 &&
          live.surface_live_count==0 && live.device_live_count==0 && live.swapchain_live_count==0,
          "finite fixture releases Vulkan session ownership");
    if(glow_only) Check(rendered>=3,"both HDR glow modes and disabled glow rendered");
    else if(surfels_only) Check(rendered==4 && pixel_checks==3,"all owned surfel frame and pixel oracles executed");
    else if(hdr_only) Check(rendered==6&&pixel_checks==4,"all owned HDR frame and pixel oracles executed");
    else {
        Check(rendered>=37 && pixel_checks>=50,"actual renderer and pixel oracles executed");
        Check(gaussian_pixel_checks>=32 && gaussian_measurements.GetCount()==2,
              "Gaussian analytical pixels and both 150000-point and maximum-budget native measurements executed");
    }
    Cout()<<"Ui3DMaterialTest: "<<checks<<" checks, "<<pixel_checks<<" pixel checks, "<<rendered
          <<" actual GPU frames, "<<failures<<" failures"<<EOL;
    if(!output_folder.IsEmpty()) {
        ValueMap report; report.Add("checks",checks); report.Add("pixel_checks",pixel_checks);
        report.Add("gpu_frames",rendered); report.Add("failures",failures);
        report.Add("failure_messages",failure_messages);
        report.Add("gaussian_pixel_checks",gaussian_pixel_checks);
        report.Add("gaussian_measurements",gaussian_measurements);
        report.Add("uniform_blend_precision",gaussian_precision);
        report.Add("metric_camera_checks",metric_camera_checks);
        report.Add("evidence","Owned production-renderer Vulkan targets; not final-screen presentation.");
        if(!SaveFile(AppendFileName(output_folder,"report.json"),AsJSON(report,true))) SetExitCode(2);
    }
    if(failures) SetExitCode(1);
}
