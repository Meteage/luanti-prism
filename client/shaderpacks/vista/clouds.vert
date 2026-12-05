// Vista cloud vertex shader.
//
// The built-in cloud mesh is made from flat box faces. Passing the UV and the
// local vertex position to the fragment shader lets it soften the rectangular
// face borders and add a procedural density pattern.

uniform lowp vec4 materialColor;

VARYING_ lowp vec4 varColor;
VARYING_ lowp vec2 varUV;
VARYING_ highp vec3 varPos;
VARYING_ highp vec3 varNormal;
VARYING_ highp vec3 eyeVec;

void main(void)
{
	gl_Position = mWorldViewProj * inVertexPosition;

	varColor = inVertexColor * materialColor;
	varUV = inTexCoord0.st;
	varPos = inVertexPosition.xyz;
	varNormal = inVertexNormal;
	eyeVec = -(mWorldView * inVertexPosition).xyz;
}
