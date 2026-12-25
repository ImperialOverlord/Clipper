// Drawing an overlay into the recorded frame. Its picture comes with straight alpha: colour and opacity apart, and whatever colour the
// see-through parts have (black, mostly). Filtering such texels as they are mixes that colour into every edge - a dark fringe round
// text and shapes at any size but 1:1. So each texel is multiplied by its opacity first and the filter works on that:
//     c = sum(w * rgb * a),  A = sum(w * a),  out = c + (1 - A) * frame        (blend ONE, INV_SRC_ALPHA)
// Drawn smaller than it is, the footprint of an output pixel covers several texels: n x n bilinear taps over it (n from the
// derivatives, 1 at 1:1 or enlarged), so thin lines don't break up or shimmer as the overlay moves.
#pragma once
static const char kOvPs[] =
    "Texture2D tx;struct O{float4 p:SV_Position;float2 t:TEXCOORD;};"
    "float4 at(int2 q,int2 m){float4 c=tx.Load(int3(clamp(q,int2(0,0),m),0));c.rgb*=c.a;return c;}"
    "float4 bl(float2 t,float2 sz){float2 p=t*sz-0.5,b=floor(p),f=p-b;int2 q=int2(b),m=int2(sz)-1;"
    "return lerp(lerp(at(q,m),at(q+int2(1,0),m),f.x),lerp(at(q+int2(0,1),m),at(q+int2(1,1),m),f.x),f.y);}"
    "float4 ov(O i):SV_Target{float w,h;tx.GetDimensions(w,h);float2 sz=float2(w,h);"
    "float2 st=float2(abs(ddx(i.t.x)),abs(ddy(i.t.y)));int n=clamp((int)ceil(max(st.x*w,st.y*h)*0.5-0.01),1,4);"
    "float4 c=0;[loop]for(int y=0;y<n;y++)[loop]for(int x=0;x<n;x++)c+=bl(i.t+st*((float2(x,y)+0.5)/n-0.5),sz);return c/(n*n);}";
