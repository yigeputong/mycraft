// 天空片元着色器。
//
// 逐像素把 NDC 反投影回世界，得到视线方向，再按旧客户端 sky.frag 的同一套公式
// 混出天空：地平线/天顶渐变 + 日出日落辉光 + 太阳圆盘 + 夜间星空。
//
// 天空不参与地形光照，纯粹是背景。常量与地形同尺寸（80 字节），GL 变体用 UBO
// 顶替 push constant，靠 USE_OPENGL 宏切换——与 terrain.vert.hlsl 保持一致。

struct SkyConstantsData {
    // view * projection 的逆：把 NDC 反投影回世界。
    float4x4 inv_view_projection;
    // .x = timeOfDay(0..24)，.yzw = 相机世界坐标（反投影后要减掉它才是方向）。
    float4 time_and_camera;
};

#ifdef USE_OPENGL
ConstantBuffer<SkyConstantsData> sky_constants : register(b2, space0);
#else
[[vk::push_constant]] ConstantBuffer<SkyConstantsData> sky_constants;
#endif

struct PSInput {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 ndc : TEXCOORD0;
};

// 与客户端 Sky::sunDirection 保持同一条公式（单元测试锁它们一致）。
float3 sun_direction(float time_of_day) {
    float angle = (time_of_day / 24.0F) * 6.2831853F - 1.5707963F;
    return normalize(float3(cos(angle), sin(angle), 0.3F));
}

float hash13(float3 p) {
    p = frac(p * 0.1031F);
    p += dot(p, p.yzx + 33.33F);
    return frac((p.x + p.y) * p.z);
}

float4 main(PSInput input) : SV_Target {
    const float time_of_day = sky_constants.time_and_camera.x;
    const float3 camera = sky_constants.time_and_camera.yzw;

    // ndc.z = 1 是远平面；反投影得到远点，再减相机才是与视锥一致的方向。
    const float4 far_point = mul(sky_constants.inv_view_projection, float4(input.ndc, 1.0F, 1.0F));
    const float3 dir = normalize(far_point.xyz / far_point.w - camera);

    const float3 sun = sun_direction(time_of_day);
    const float sun_height = sun.y;
    const float day_factor = clamp(sun_height * 2.0F, 0.0F, 1.0F);
    const float twilight = clamp(1.0F - abs(sun_height) * 3.0F, 0.0F, 1.0F);

    // 白天略提亮地平线与天顶，并与地形/远景的雾色(.70,.82,.94)衔接。
    const float3 day_horizon = float3(0.72F, 0.84F, 0.95F);
    const float3 day_zenith = float3(0.30F, 0.55F, 0.91F);
    const float3 night_horizon = float3(0.03F, 0.04F, 0.09F);
    const float3 night_zenith = float3(0.01F, 0.01F, 0.04F);

    const float3 horizon = lerp(night_horizon, day_horizon, day_factor);
    const float3 zenith = lerp(night_zenith, day_zenith, day_factor);
    const float gradient = clamp(dir.y * 0.5F + 0.5F, 0.0F, 1.0F);
    float3 color = lerp(horizon, zenith, pow(gradient, 0.6F));

    const float sun_dot = max(dot(dir, sun), 0.0F);
    color += float3(1.0F, 0.45F, 0.15F) * pow(sun_dot, 8.0F) * twilight * 1.5F;
    color += float3(1.0F, 0.95F, 0.85F) * pow(sun_dot, 800.0F) * clamp(sun_height * 4.0F, 0.0F, 1.0F);

    // 星星只在太阳落到地平线以下时出现，用它当遮罩避免白天闪烁。
    const float star_night = clamp(-sun_height * 4.0F, 0.0F, 1.0F);
    if (star_night > 0.0F && dir.y > 0.0F) {
        const float3 cell = floor(dir * 120.0F);
        const float star = smoothstep(0.997F, 1.0F, hash13(cell));
        color += float3(star, star, star) * star_night;
    }
    return float4(color, 1.0F);
}
