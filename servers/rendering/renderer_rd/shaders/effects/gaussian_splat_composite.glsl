#[vertex]

#version 450

#VERSION_DEFINES

void main() {
	vec2 base_arr[3] = vec2[](vec2(-1.0, -1.0), vec2(-1.0, 3.0), vec2(3.0, -1.0));
	gl_Position = vec4(base_arr[gl_VertexIndex], 0.0, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(set = 0, binding = 0) uniform sampler2D source_color;

layout(location = 0) out vec4 frag_color;

vec3 srgb_to_linear(vec3 p_color) {
	return mix(pow((p_color + vec3(0.055)) * (1.0 / 1.055), vec3(2.4)), p_color * (1.0 / 12.92), lessThan(p_color, vec3(0.04045)));
}

void main() {
	vec4 color = texelFetch(source_color, ivec2(gl_FragCoord.xy), 0);
	if (color.a <= 0.0) {
		discard;
	}

	frag_color = vec4(srgb_to_linear(color.rgb / color.a) * color.a, color.a);
}
