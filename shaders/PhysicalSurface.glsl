// Linear-light material functions shared by Stage viewport and offline shader adapters.
// Inputs are linear RGB. Irradiance is E (incident diffuse light), without base colour.
const float stagePi = 3.14159265;

struct StageSurface {
    vec3 base;
    float metal;
    float rough;
    float occlusion;
    vec3 emission;
};

vec3 stageFresnel(vec3 f0, float cosTheta)
{
    return f0 + (1.0 - f0) * pow(1.0 - clamp(cosTheta, 0.0, 1.0), 5.0);
}

vec3 stageDirect(StageSurface s, vec3 n, vec3 v, vec3 l, vec3 radiance)
{
    float nl = max(dot(n, l), 0.0), nv = max(dot(n, v), 0.0);
    if (nl <= 0.0 || nv <= 0.0) return vec3(0.0);
    vec3 h = normalize(v + l);
    float nh = max(dot(n, h), 0.0);
    float alpha = max(s.rough * s.rough, 0.0025);
    float a2 = alpha * alpha;
    float d = nh * nh * (a2 - 1.0) + 1.0;
    float distribution = a2 / (stagePi * d * d);
    float visibility = 0.5 / max(nl * sqrt(a2 + (1.0 - a2) * nv * nv)
                               + nv * sqrt(a2 + (1.0 - a2) * nl * nl), 0.00001);
    vec3 f = stageFresnel(mix(vec3(0.04), s.base, s.metal), dot(v, h));
    // For uncoated materials, diffuse light crosses the dielectric
    // boundary twice. A grazing view or light leaves less energy for it.
    float through = (1.0 - stageFresnel(vec3(.04), nl).r)
                  * (1.0 - stageFresnel(vec3(.04), nv).r);
    vec3 diffuse = through * (1.0 - s.metal) * s.base / stagePi;
    return (diffuse + distribution * visibility * f) * radiance * nl;
}

vec3 stageIndirect(StageSurface s, vec3 e)
{
    return (1.0 - s.metal) * 0.96 * s.base * max(e, vec3(0.0)) * s.occlusion / stagePi;
}
