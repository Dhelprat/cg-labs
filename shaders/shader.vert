#version 450

layout (location = 0) in vec3 v_position;
layout (location = 1) in vec3 v_normal;
layout (location = 2) in vec2 v_uv;

layout (location = 0) out vec3 f_position;
layout (location = 1) out vec3 f_normal;
layout (location = 2) out vec2 f_uv;
layout (location = 3) out vec4 f_shadow_position;
layout (location = 4) out vec4 f_spot_shadow_position;

layout (binding = 0, std140) uniform SceneUniforms {
	mat4 view_projection;
	mat4 shadow_projection;
	mat4 spot_shadow_projection;
} scene;

layout (binding = 1, std140) uniform ModelUniforms {
	mat4 model;
	vec4 albedo_color;
	vec4 specular_color;
	vec4 material;
} model_data;

void main() {
	vec4 position = model_data.model * vec4(v_position, 1.0f);

	mat3 normal_matrix = mat3(transpose(inverse(model_data.model)));
	vec3 normal = normal_matrix * v_normal;

	gl_Position = scene.view_projection * position;

	f_position = position.xyz;
	f_normal = normalize(normal);
	f_uv = v_uv;
	f_shadow_position = scene.shadow_projection * position;
	f_spot_shadow_position = scene.spot_shadow_projection * position;
}
