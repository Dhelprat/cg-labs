#version 450

// Входные данные из вершинного шейдера
layout (location = 0) in vec3 f_position;  // Позиция фрагмента в мировых координатах
layout (location = 1) in vec3 f_normal;    // Нормаль фрагмента
layout (location = 2) in vec2 f_uv;        // Текстурные координаты
layout (location = 3) in vec4 f_shadow_position; // Позиция во фрагменте тени
layout (location = 4) in vec4 f_spot_shadow_position; // Позиция в карте тени прожектора

// Выходной цвет фрагмента
layout (location = 0) out vec4 final_color;

// ============================================================================
// СТРУКТУРЫ ИСТОЧНИКОВ СВЕТА
// ============================================================================

struct DirectionalLight {
	vec4 direction;
	vec4 color;
};

struct PointLight {
	vec4 position;
	vec4 color;
};

struct Spotlight {
	vec4 position;
	vec4 direction;
	vec4 color;
	vec4 cone_angles;
};

struct LightingData {
	vec4 ambient_color;
	DirectionalLight directional_light;
};

// ============================================================================
// UNIFORM БУФЕРЫ И СЭМПЛЕРЫ
// ============================================================================

// Данные сцены
layout (binding = 0, std140) uniform SceneUniforms {
	mat4 view_projection;
	mat4 shadow_projection;
	mat4 spot_shadow_projection;
	vec4 camera_position;
	LightingData lighting;
} scene;

// Данные модели
layout (binding = 1, std140) uniform ModelUniforms {
	mat4 model;
	vec4 albedo_color;
	vec4 specular_color;
	vec4 material;  // x = shininess, y = use_texture, z = unused, w = unused
} model_data;

// Точечные источники света
layout (binding = 2, std430) readonly buffer PointLightsBuffer {
	uint count;
	uint _pad0;
	uint _pad1;
	uint _pad2;
	PointLight lights[];
} point_lights;

// Прожекторы
layout (binding = 3, std430) readonly buffer SpotlightsBuffer {
	uint count;
	uint _pad0;
	uint _pad1;
	uint _pad2;
	Spotlight lights[];
} spotlights;

// ТЕКСТУРА (combined image sampler)
layout (binding = 4) uniform sampler2D albedo_texture;
layout (binding = 5) uniform sampler2DShadow shadow_texture;
layout (binding = 6) uniform sampler2DShadow spot_shadow_texture;

// ============================================================================
// ГЛАВНАЯ ФУНКЦИЯ ФРАГМЕНТНОГО ШЕЙДЕРА
// ============================================================================

void main() {
	const float shadow_texel_size = 1.0 / 2048.0; // 2048 = shadow_map_size

	// Нормализация нормали и вектора к камере
	vec3 N = normalize(f_normal);
	vec3 V = normalize(scene.camera_position.xyz - f_position);
	
	// Определяем, используется ли текстура
	bool use_texture = model_data.material.y > 0.5;
	
	// Получаем базовый цвет (из текстуры или из uniform-буфера)
	vec3 base_color;
	if (use_texture) {
		// СЭМПЛИРУЕМ ТЕКСТУРУ используя текстурные координаты
		base_color = texture(albedo_texture, f_uv).rgb;
	} else {
		// Используем цвет из uniform-буфера
		base_color = model_data.albedo_color.xyz;
	}
	
	// Свойства материала для модели Блинн-Фонга
	vec3 k_a = base_color;  // Ambient (рассеянный)
	vec3 k_d = base_color;  // Diffuse (диффузный)
	vec3 k_s = model_data.specular_color.xyz;  // Specular (зеркальный)
	float shininess = model_data.material.x;  // Блеск
	
	// Начинаем с ambient освещения
	vec3 ambient = scene.lighting.ambient_color.xyz * k_a;
	vec3 result = ambient;

	// Координаты для карты теней
vec3 shadow_coord = f_shadow_position.xyz / f_shadow_position.w;
shadow_coord.xy = shadow_coord.xy * 0.5 + 0.5;
vec3 spot_shadow_coord = f_spot_shadow_position.xyz / f_spot_shadow_position.w;
spot_shadow_coord.xy = spot_shadow_coord.xy * 0.5 + 0.5;
float shadow_factor = 1.0;
	
	// ============================================================================
	// НАПРАВЛЕННЫЙ СВЕТ
	// ============================================================================
	
	vec3 L_dir = normalize(-scene.lighting.directional_light.direction.xyz);
	float NdotL_dir = max(dot(N, L_dir), 0.0);
	
	if (NdotL_dir > 0.0) {
		if (shadow_coord.x >= 0.0 && shadow_coord.x <= 1.0 &&
		    shadow_coord.y >= 0.0 && shadow_coord.y <= 1.0 &&
		    shadow_coord.z >= 0.0 && shadow_coord.z <= 1.0) {
			float bias = max(0.0008, 0.002 * (1.0 - dot(N, L_dir)));
			float accum = 0.0;
			for (int x = -1; x <= 1; ++x) {
				for (int y = -1; y <= 1; ++y) {
					vec2 offset = vec2(float(x), float(y)) * shadow_texel_size;
					accum += texture(shadow_texture, vec3(shadow_coord.xy + offset, shadow_coord.z - bias));
				}
			}
			shadow_factor = accum / 9.0;
		}

		// Diffuse компонент
		vec3 diffuse = k_d * scene.lighting.directional_light.color.xyz * NdotL_dir;
		
		// Blinn-Phong specular компонент
		vec3 H_dir = normalize(L_dir + V);
		float NdotH_dir = max(dot(N, H_dir), 0.0);
		vec3 specular = k_s * scene.lighting.directional_light.color.xyz * pow(NdotH_dir, shininess);
		
		result += (diffuse + specular) * shadow_factor;
	}
	
	// ============================================================================
	// ТОЧЕЧНЫЕ ИСТОЧНИКИ СВЕТА (с затуханием по закону обратных квадратов)
	// ============================================================================
	
	uint point_light_count = point_lights.count;
	for (uint i = 0; i < point_light_count && i < 8; i++) {
		vec3 L_vec = point_lights.lights[i].position.xyz - f_position;
		float distance = length(L_vec);
		vec3 L = normalize(L_vec);
		
		// Затухание по закону обратных квадратов
		float attenuation = 1.0 / (distance * distance);
		
		float NdotL = max(dot(N, L), 0.0);
		
		if (NdotL > 0.0) {
			// Diffuse компонент
			vec3 diffuse = k_d * point_lights.lights[i].color.xyz * NdotL * attenuation;
			
			// Blinn-Phong specular компонент
			vec3 H = normalize(L + V);
			float NdotH = max(dot(N, H), 0.0);
			vec3 specular = k_s * point_lights.lights[i].color.xyz * pow(NdotH, shininess) * attenuation;
			
			result += diffuse + specular;
		}
	}
	
	// ============================================================================
	// ПРОЖЕКТОРЫ (с затуханием по углу и расстоянию)
	// ============================================================================
	
	uint spotlight_count = spotlights.count;
	for (uint i = 0; i < spotlight_count && i < 4; i++) {
		vec3 L_vec = spotlights.lights[i].position.xyz - f_position;
		float distance = length(L_vec);
		vec3 L = normalize(L_vec);
		vec3 spot_dir = normalize(spotlights.lights[i].direction.xyz);
		
		// Угол между направлением света и направлением к фрагменту
		float cos_angle = dot(-L, spot_dir);
		
		// Плавное затухание между внутренним и внешним углом конуса
		float inner_cone = spotlights.lights[i].cone_angles.x;
		float outer_cone = spotlights.lights[i].cone_angles.y;
		float spot_factor = smoothstep(outer_cone, inner_cone, cos_angle);
		
		// Затухание по закону обратных квадратов
		float distance_attenuation = 1.0 / (distance * distance);
		float attenuation = distance_attenuation * spot_factor;
		
		float NdotL = max(dot(N, L), 0.0);
		
		if (NdotL > 0.0 && spot_factor > 0.0) {
			float this_spot_shadow = 1.0;
			if (i == 0 &&
			    spot_shadow_coord.x >= 0.0 && spot_shadow_coord.x <= 1.0 &&
			    spot_shadow_coord.y >= 0.0 && spot_shadow_coord.y <= 1.0 &&
			    spot_shadow_coord.z >= 0.0 && spot_shadow_coord.z <= 1.0) {
				float bias = max(0.0008, 0.002 * (1.0 - dot(N, L)));
				float accum = 0.0;
				for (int x = -1; x <= 1; ++x) {
					for (int y = -1; y <= 1; ++y) {
						vec2 offset = vec2(float(x), float(y)) * shadow_texel_size;
						accum += texture(spot_shadow_texture, vec3(spot_shadow_coord.xy + offset, spot_shadow_coord.z - bias));
					}
				}
				this_spot_shadow = accum / 9.0;
			}

			// Diffuse компонент
			vec3 diffuse = k_d * spotlights.lights[i].color.xyz * NdotL * attenuation * this_spot_shadow;
			
			// Blinn-Phong specular компонент
			vec3 H = normalize(L + V);
			float NdotH = max(dot(N, H), 0.0);
			vec3 specular = k_s * spotlights.lights[i].color.xyz * pow(NdotH, shininess) * attenuation * this_spot_shadow;
			
			result += diffuse + specular;
		}
	}
	
	// Итоговый цвет
	final_color = vec4(result, 1.0f);
}
