//-----------------------------------------------------------------------------
// The MIT License
// Copyright © 2017 Daniel Forsberg
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions: The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
// Buffer B contains the accumulated color seen in the final image.
// Each frame particle lines from Buffer A are additively rendered on top of the image 
// from previous frame while the whole image slowly blends back to the background gradient.
//-----------------------------------------------------------------------------

#define NUM_PARTICLES 16

#define MOD3 vec3( 443.8975, 397.2973, 491.1871 )

float hash12( vec2 p )
{
	vec3 p3 = fract( vec3( p.xyx ) * MOD3 );
	p3 += dot( p3, p3.yzx + 19.19 );
	return fract( ( p3.x + p3.y ) * p3.z );
}

vec3 hash32( vec2 seed )
{
	vec3 p3 = fract( vec3( seed.xyx ) * MOD3 );
	p3 += dot( p3, p3.yxz + 19.19 );
	return fract( vec3( ( p3.x + p3.y ) * p3.z, ( p3.x + p3.z ) * p3.y, ( p3.y + p3.z ) * p3.x ) );
}

vec3 ditherRGB( vec3 color, vec2 seed )
{
	return color + hash12( seed ) / 255.0f;
}

float distanceToLine( vec2 a, vec2 b, vec2 p )
{
	vec2 v = b - a;
    vec2 w = p - a;
    float c1 = dot( v, w );
    if( c1 <= 0.0 )
        return distance( p, a );
    float c2 = dot( v, v );
    if( c2 <= c1 )
        return distance( p, b );
    float c = c1 / c2;
    vec2 d = a + c * v;
    return distance( p, d );
}

void mainImage( out vec4 fragColor, in vec2 fragCoord )
{
    vec2 uv = fragCoord.xy / iResolution.xy;
    float c = mix( 0.1, 0.6, uv.y );
    vec4 bgColor = vec4( ditherRGB( vec3( c, c, c ), fragCoord.xy ), 1.0 );
    
    vec4 newColor = texelFetch( iChannel1, ivec2( fragCoord ), 0 );

    for( int index = 0; index < NUM_PARTICLES; ++index )
    {
        vec4 state0 = texelFetch( iChannel0, ivec2( index, 0 ), 0 );
        vec2 pos0 = state0.xy * iResolution.xy;
        
        int nextIndex = ( index + 1 ) % NUM_PARTICLES;
        vec4 state1 = texelFetch( iChannel0, ivec2( nextIndex, 0 ), 0 );
        vec2 pos1 = state1.xy * iResolution.xy;
        
        if( distanceToLine( pos0, pos1, fragCoord.xy ) < 1.0 )
        {
            newColor.rgb += 0.05 * vec3( 243, 60, 10 ) / 255.0;
        }
    }
    
	float t = 0.5 * iTimeDelta;
    if( iMouse.z > 0.0 )
       t = 1.0;
    
    fragColor = mix( newColor, bgColor, t );
}
