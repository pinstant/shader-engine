// The MIT License
// Copyright © 2016 Inigo Quilez
// https://www.youtube.com/@InigoQuilez
// https://iquilezles.org
// The old school demoscene effect, deformation feedback. An article from 2002
// describing it: https://iquilezles.org/articles/feedbackfx

const float th = 0.06;

void mainImage( out vec4 fragColor, in vec2 fragCoord )
{
    vec2 q = fragCoord/iResolution.xy;

	fragColor = 1.4*texture( iChannel0, 0.5+(q-0.5)*(1.0-2.0*th) );
}