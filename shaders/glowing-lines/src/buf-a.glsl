//-----------------------------------------------------------------------------
// The MIT License
// Copyright © 2017 Daniel Forsberg
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions: The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
// Buffer A contains particles state (position and velocity) in texels (0, 0) ... (0, NUM_PARTICLES).
// Each frame previous particle state is loaded, simulated and saved back to the same buffer.
// Particles form a line ring where every particle tries to approach its neighbors leading to unpredictable motion.
//-----------------------------------------------------------------------------

#define NUM_PARTICLES 16

void mainImage( out vec4 fragColor, in vec2 fragCoord )
{
    int index = int( fragCoord.x );
    if( index >= NUM_PARTICLES )
        return;
    
    vec4 particleState = texelFetch( iChannel0, ivec2( index, 0 ), 0 );
    
    if( iFrame < 10 )
    {
        // Initialize particle state
        particleState = texelFetch( iChannel1, ivec2( index, 0 ), 0 );
        particleState.zw = 0.3 * ( particleState.zw - 0.5 );
    }
    
    vec2 position = particleState.xy;
    vec2 velocity = particleState.zw;
    
    float timeStep = iTimeDelta;
    float halfTimeStep = 0.5 * timeStep;
    
    // Half position update
    position += velocity * halfTimeStep;
    
    // Accelerate towards next particle
    int nextIndex = ( index + 1 ) % NUM_PARTICLES;
    vec2 nextPos = texelFetch( iChannel0, ivec2( nextIndex, 0 ), 0 ).xy;
    velocity += 0.01 * normalize( nextPos - position ) * timeStep;
    
    // Accelerate towards previous particle
    int prevIndex = ( index - 1 ) % NUM_PARTICLES;
    vec2 prevPos = texelFetch( iChannel0, ivec2( prevIndex, 0 ), 0 ).xy;
    velocity += 0.01 * normalize( prevPos - position ) * timeStep;
    
    // Half position update
    position += velocity * halfTimeStep;
    
    // Screen edge collisions
    if( position.y < 0.0 )
       	velocity.y *= -1.0;
    if( position.x < 0.0 )
       	velocity.x *= -1.0;
    if( position.y >= 1.0 )
       	velocity.y *= -1.0;
    if( position.x >= 1.0 )
       	velocity.x *= -1.0;
    
    fragColor = vec4( position.xy, velocity.xy );
}