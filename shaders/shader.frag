#version 450

// Входные данные из вершинного шейдера
layout (location = 0) in vec3 f_position;  // Позиция фрагмента в мировых координатах
layout (location = 1) in vec3 f_normal;    // Нормаль фрагмента
layout (location = 2) in vec2 f_uv;        // Текстурные координаты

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

// ============================================================================
// ГЛАВНАЯ ФУНКЦИЯ ФРАГМЕНТНОГО ШЕЙДЕРА
// ============================================================================

void main() {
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
	
	// ============================================================================
	// НАПРАВЛЕННЫЙ СВЕТ
	// ============================================================================
	
	vec3 L_dir = normalize(scene.lighting.directional_light.direction.xyz);
	float NdotL_dir = max(dot(N, L_dir), 0.0);
	
	if (NdotL_dir > 0.0) {
		// Diffuse компонент
		vec3 diffuse = k_d * scene.lighting.directional_light.color.xyz * NdotL_dir;
		
		// Blinn-Phong specular компонент
		vec3 H_dir = normalize(L_dir + V);
		float NdotH_dir = max(dot(N, H_dir), 0.0);
		vec3 specular = k_s * scene.lighting.directional_light.color.xyz * pow(NdotH_dir, shininess);
		
		result += diffuse + specular;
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
			// Diffuse компонент
			vec3 diffuse = k_d * spotlights.lights[i].color.xyz * NdotL * attenuation;
			
			// Blinn-Phong specular компонент
			vec3 H = normalize(L + V);
			float NdotH = max(dot(N, H), 0.0);
			vec3 specular = k_s * spotlights.lights[i].color.xyz * pow(NdotH, shininess) * attenuation;
			
			result += diffuse + specular;
		}
	}
	
	// Итоговый цвет
	final_color = vec4(result, 1.0f);
}
