#include <cstdint>
#include <algorithm>
#include <climits>
#include <cstring>
#include <vector>
#include <iostream>
#include <fstream>
#include <cmath>

#include <veekay/veekay.hpp>

#include <vulkan/vulkan_core.h>
#include <imgui.h>
#include <lodepng.h>

namespace {

// Максимальное количество моделей в сцене
constexpr uint32_t max_models = 1024;

// ============================================================================
// СТРУКТУРЫ ДАННЫХ
// ============================================================================

// Структура вершины: содержит позицию, нормаль и текстурные координаты
struct Vertex {
	veekay::vec3 position;  // Позиция вершины в 3D пространстве
	veekay::vec3 normal;    // Нормаль для расчета освещения
	veekay::vec2 uv;        // Текстурные координаты
};

// Структура направленного источника света (светит в одном направлении, как солнце)
struct DirectionalLight {
	veekay::vec4 direction;  // Направление света
	veekay::vec4 color;      // Цвет и интенсивность света
};

// Структура точечного источника света (светит во все стороны из одной точки)
struct PointLight {
	veekay::vec4 position;  // Позиция источника света
	veekay::vec4 color;     // Цвет и интенсивность света
};

// Структура прожекторного источника света (светит конусом)
struct Spotlight {
	veekay::vec4 position;     // Позиция прожектора
	veekay::vec4 direction;    // Направление прожектора
	veekay::vec4 color;        // Цвет и интенсивность света
	veekay::vec4 cone_angles;  // Внутренний и внешний углы конуса (в косинусах)
};

// Структура данных освещения сцены
struct LightingData {
	veekay::vec4 ambient_color;             // Цвет рассеянного освещения
	DirectionalLight directional_light;     // Направленный источник света
};

// Uniform-буфер для данных сцены (передается в шейдеры)
struct SceneUniforms {
	veekay::mat4 view_projection;  // Матрица вид-проекция (камера)
	veekay::vec4 camera_position;  // Позиция камеры
	LightingData lighting;         // Данные освещения
};

// Uniform-буфер для данных модели (передается в шейдеры)
struct ModelUniforms {
	veekay::mat4 model;             // Матрица трансформации модели
	veekay::vec4 albedo_color;      // Базовый цвет (диффузный компонент)
	veekay::vec4 specular_color;    // Цвет зеркального отражения
	veekay::vec4 material;          // Параметры материала (shininess, use_texture, 0, 0)
};

// Структура меша (геометрии объекта)
struct Mesh{
	veekay::graphics::Buffer* vertex_buffer;  // Буфер вершин
	veekay::graphics::Buffer* index_buffer;   // Буфер индексов
	uint32_t indices;                         // Количество индексов
};

// Структура трансформации объекта (положение, масштаб, поворот)
struct Transform {
	veekay::vec3 position = {};                    // Позиция в мире
	veekay::vec3 scale = {1.0f, 1.0f, 1.0f};      // Масштаб
	veekay::vec3 rotation = {};                    // Поворот (в градусах)

	// Функция для расчета матрицы модели из трансформации
	veekay::mat4 matrix() const;
	
	// Функция для получения матрицы только вращения (для направлений)
	veekay::mat4 rotation_matrix() const;
};

// Игровой объект (базовый класс для всех объектов сцены)
struct GameObject {
	Transform transform;  // Трансформация объекта

	// Функция анимации вращения
	void animate_rotate(veekay::vec3 direction, double time)
	{
		transform.rotation.x += direction.x * float(time);
		transform.rotation.y += direction.y * float(time);
		transform.rotation.z += direction.z * float(time);
	}
};

// Структура материала (визуальные свойства поверхности)
struct Material
{
	veekay::vec3 albedo_color;                          // Базовый цвет
	veekay::vec3 specular_color = {0.5f, 0.5f, 0.5f};  // Цвет зеркального отражения
	float shininess = 32.0f;                            // Блеск (чем больше, тем меньше пятно блика)
	bool use_texture = false;                           // Флаг использования текстуры
};

// ============================================================================
// ПРЕДУСТАНОВЛЕННЫЕ МАТЕРИАЛЫ
// ============================================================================

// Стандартный серый материал
Material Standart = {
	.albedo_color = veekay::vec3{0.6f, 0.6f, 0.6f},
	.specular_color = {0.5f, 0.5f, 0.5f},
	.shininess = 50.0f,
	.use_texture = false
};

// Металлический синий материал (высокий блеск)
Material MettalicBlue = {
	.albedo_color = veekay::vec3{0.2f, 0.2f, 0.8f},
	.specular_color = veekay::vec3{0.2f, 0.2f, 0.8f},
	.shininess = 150.0f,
	.use_texture = false
};

// Матовый зеленый материал (низкий блеск)
Material MateGreen = {
	.albedo_color = veekay::vec3{0.2f, 0.8f, 0.2f},
	.specular_color = veekay::vec3{0.1f, 0.1f, 0.1f},
	.shininess = 1.0f,
	.use_texture = false
};

// Средне-блестящий красный материал
Material MediumRed = {
	.albedo_color = veekay::vec3{0.8f, 0.2f, 0.2f},
	.specular_color = veekay::vec3{0.3f, 0.3f, 0.3f},
	.shininess = 32.0f,
	.use_texture = false
};

// Желтый материал для шаров
Material YellowShiny = {
	.albedo_color = veekay::vec3{0.9f, 0.9f, 0.2f},
	.specular_color = veekay::vec3{0.7f, 0.7f, 0.3f},
	.shininess = 80.0f,
	.use_texture = false
};

// Материал с текстурой для маяка
Material TexturedMaterial = {
	.albedo_color = veekay::vec3{1.0f, 1.0f, 1.0f},  // Белый (текстура не будет окрашиваться)
	.specular_color = veekay::vec3{0.5f, 0.5f, 0.5f},
	.shininess = 100.0f,
	.use_texture = true  // Используем текстуру
};

// Модель (3D объект с геометрией и материалом)
struct Model : GameObject {
	Mesh mesh;          // Геометрия модели
	std::string title;  // Название модели (для UI)
	Material material;  // Материал модели
};

// ============================================================================
// КАМЕРА
// ============================================================================

struct Camera {
	// Константы камеры по умолчанию
	constexpr static float default_fov = 60.0f;          // Угол обзора
	constexpr static float default_near_plane = 0.01f;   // Ближняя плоскость отсечения
	constexpr static float default_far_plane = 100.0f;   // Дальняя плоскость отсечения

	veekay::vec3 position = {};   // Позиция камеры
	veekay::vec3 rotation = {};   // Поворот камеры (pitch, yaw, roll)

	float fov = default_fov;             // Поле зрения
	float near_plane = default_near_plane;  // Ближняя плоскость
	float far_plane = default_far_plane;    // Дальняя плоскость

	// Функция расчета матрицы вида (обычный режим)
	veekay::mat4 view() const;

	bool LookAt = true;                      // Флаг режима Look-At
	veekay::vec3 target_position = {0, 0, 0};  // Целевая точка для Look-At режима
	
	// Функция расчета матрицы вида в режиме Look-At
	veekay::mat4 lookAt_view() const;

	// Функция расчета матрицы вид-проекция
	veekay::mat4 view_projection(float aspect_ratio) const;
};

// ============================================================================
// ГЛОБАЛЬНЫЕ ОБЪЕКТЫ СЦЕНЫ
// ============================================================================

inline namespace {
	// Камера сцены (начальная позиция и поворот)
	Camera camera{
		.position = {0.0f, -0.5f, -5.0f},
		.rotation = {0.0f, 0.0f, 0.0f}
	};

	// Вектор всех моделей в сцене
	std::vector<Model> models;
}

// ============================================================================
// ПРИМИТИВЫ (ПЛОСКОСТЬ, КУБ, СФЕРА)
// ============================================================================

// Структура плоскости
struct Plane : Model {
	Plane(veekay::vec3 position, Material material = Standart, std::string title = "None")
	{
		// Создаем вершины плоскости (4 угла)
		std::vector<Vertex> vertices = {
			{{-5.0f, 0.0f, 5.0f}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f}},  // Левый верхний
			{{5.0f, 0.0f, 5.0f}, {0.0f, -1.0f, 0.0f}, {1.0f, 0.0f}},   // Правый верхний
			{{5.0f, 0.0f, -5.0f}, {0.0f, -1.0f, 0.0f}, {1.0f, 1.0f}},  // Правый нижний
			{{-5.0f, 0.0f, -5.0f}, {0.0f, -1.0f, 0.0f}, {0.0f, 1.0f}}, // Левый нижний
		};

		// Индексы для двух треугольников (образуют плоскость)
		std::vector<uint32_t> indices = {
			0, 1, 2, 2, 3, 0
		};

		// Создаем буфер вершин в видеопамяти
		mesh.vertex_buffer = new veekay::graphics::Buffer(
			vertices.size() * sizeof(Vertex), vertices.data(),
			VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);

		// Создаем буфер индексов в видеопамяти
		mesh.index_buffer = new veekay::graphics::Buffer(
			indices.size() * sizeof(uint32_t), indices.data(),
			VK_BUFFER_USAGE_INDEX_BUFFER_BIT);

		mesh.indices = uint32_t(indices.size());

		// Создаем модель и добавляем в список моделей сцены
		Model m;
		m.transform.position = position;
		m.mesh = mesh;
		m.material = material;
		m.title = title;

		models.push_back(m);
	}
};

// Структура куба
struct Cube : Model {
	Cube(veekay::vec3 position, Material material = Standart, std::string title = "None", veekay::vec3 scale = {1.f,1.f,1.f})
	{
		// Создаем вершины куба (24 вершины - по 4 на каждую из 6 граней)
		std::vector<Vertex> vertices = {
			// Передняя грань (Z-)
			{{-0.5f, -0.5f, -0.5f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f}},
			{{+0.5f, -0.5f, -0.5f}, {0.0f, 0.0f, -1.0f}, {1.0f, 0.0f}},
			{{+0.5f, +0.5f, -0.5f}, {0.0f, 0.0f, -1.0f}, {1.0f, 1.0f}},
			{{-0.5f, +0.5f, -0.5f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f}},

			// Правая грань (X+)
			{{+0.5f, -0.5f, -0.5f}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}},
			{{+0.5f, -0.5f, +0.5f}, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}},
			{{+0.5f, +0.5f, +0.5f}, {1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}},
			{{+0.5f, +0.5f, -0.5f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}},

			// Задняя грань (Z+)
			{{+0.5f, -0.5f, +0.5f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}},
			{{-0.5f, -0.5f, +0.5f}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}},
			{{-0.5f, +0.5f, +0.5f}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}},
			{{+0.5f, +0.5f, +0.5f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}},

			// Левая грань (X-)
			{{-0.5f, -0.5f, +0.5f}, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}},
			{{-0.5f, -0.5f, -0.5f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}},
			{{-0.5f, +0.5f, -0.5f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}},
			{{-0.5f, +0.5f, +0.5f}, {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}},

			// Нижняя грань (Y-)
			{{-0.5f, -0.5f, +0.5f}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f}},
			{{+0.5f, -0.5f, +0.5f}, {0.0f, -1.0f, 0.0f}, {1.0f, 0.0f}},
			{{+0.5f, -0.5f, -0.5f}, {0.0f, -1.0f, 0.0f}, {1.0f, 1.0f}},
			{{-0.5f, -0.5f, -0.5f}, {0.0f, -1.0f, 0.0f}, {0.0f, 1.0f}},

			// Верхняя грань (Y+)
			{{-0.5f, +0.5f, -0.5f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}},
			{{+0.5f, +0.5f, -0.5f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}},
			{{+0.5f, +0.5f, +0.5f}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}},
			{{-0.5f, +0.5f, +0.5f}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f}},
		};

		// Индексы для 12 треугольников (6 граней * 2 треугольника)
		std::vector<uint32_t> indices = {
			0, 1, 2, 2, 3, 0,        // Передняя
			4, 5, 6, 6, 7, 4,        // Правая
			8, 9, 10, 10, 11, 8,     // Задняя
			12, 13, 14, 14, 15, 12,  // Левая
			16, 17, 18, 18, 19, 16,  // Нижняя
			20, 21, 22, 22, 23, 20,  // Верхняя
		};

		// Создаем буферы
		mesh.vertex_buffer = new veekay::graphics::Buffer(
			vertices.size() * sizeof(Vertex), vertices.data(),
			VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);

		mesh.index_buffer = new veekay::graphics::Buffer(
			indices.size() * sizeof(uint32_t), indices.data(),
			VK_BUFFER_USAGE_INDEX_BUFFER_BIT);

		mesh.indices = uint32_t(indices.size());

		// Создаем модель
		Model m;
		m.transform.position = position;
		m.transform.scale = scale;
		m.mesh = mesh;
		m.material = material;
		m.title = title;

		models.push_back(m);
	}
};

// Структура сферы
struct Sphere : Model {
    Sphere(veekay::vec3 position, float radius = 0.5f, Material material = Standart, 
           std::string title = "None", int segments = 32, int rings = 16)
    {
        std::vector<Vertex> vertices;
        std::vector<uint32_t> indices;

        // Генерируем вершины сферы используя сферические координаты
        // Проходим по широте (latitude) и долготе (longitude)
        for (int lat = 0; lat <= rings; ++lat) {
            float theta = lat * M_PI / rings;  // Угол по вертикали (0 до π)
            float sin_theta = std::sin(theta);
            float cos_theta = std::cos(theta);

            for (int lon = 0; lon <= segments; ++lon) {
                float phi = lon * 2.0f * M_PI / segments;  // Угол по горизонтали (0 до 2π)
                float sin_phi = std::sin(phi);
                float cos_phi = std::cos(phi);

                // Вычисляем позицию вершины на сфере
                veekay::vec3 pos = {
                    radius * sin_theta * cos_phi,
                    radius * cos_theta,
                    radius * sin_theta * sin_phi
                };

                // Нормаль для сферы - это нормализованная позиция
                veekay::vec3 normal = veekay::vec3::normalized(pos);

                // Текстурные координаты (сферическое отображение)
                // V-координата инвертирована для переворота текстуры вверх ногами
                veekay::vec2 uv = {
                    (float)lon / segments,
                    1.0f - ((float)lat / rings)  // ИНВЕРТИРОВАНА для переворота
                };

                vertices.push_back({pos, normal, uv});
            }
        }

		// Генерируем индексы для треугольников
		for (int lat = 0; lat < rings; ++lat) {
			for (int lon = 0; lon < segments; ++lon) {
				int first = lat * (segments + 1) + lon;
				int second = first + segments + 1;

				// Первый треугольник квада
				indices.push_back(first);
				indices.push_back(second);
				indices.push_back(first + 1);

				// Второй треугольник квада
				indices.push_back(second);
				indices.push_back(second + 1);
				indices.push_back(first + 1);
			}
		}

		// Создаем буферы
		mesh.vertex_buffer = new veekay::graphics::Buffer(
			vertices.size() * sizeof(Vertex), vertices.data(),
			VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);

		mesh.index_buffer = new veekay::graphics::Buffer(
			indices.size() * sizeof(uint32_t), indices.data(),
			VK_BUFFER_USAGE_INDEX_BUFFER_BIT);

		mesh.indices = uint32_t(indices.size());

		// Создаем модель
		Model m;
		m.transform.position = position;
		m.mesh = mesh;
		m.material = material;
		m.title = title;

		models.push_back(m);
	}
};

// ============================================================================
// VULKAN ОБЪЕКТЫ
// ============================================================================

inline namespace {
	VkShaderModule vertex_shader_module;      // Вершинный шейдер
	VkShaderModule fragment_shader_module;    // Фрагментный шейдер

	VkDescriptorPool descriptor_pool;         // Пул дескрипторов
	VkDescriptorSetLayout descriptor_set_layout;  // Лейаут дескрипторов
	VkDescriptorSet descriptor_set;           // Набор дескрипторов

	VkPipelineLayout pipeline_layout;         // Лейаут графического конвейера
	VkPipeline pipeline;                      // Графический конвейер

	// Буферы для передачи данных в шейдеры
	veekay::graphics::Buffer* scene_uniforms_buffer;   // Данные сцены
	veekay::graphics::Buffer* model_uniforms_buffer;   // Данные моделей
	veekay::graphics::Buffer* point_lights_buffer;     // Точечные источники света
	veekay::graphics::Buffer* spotlights_buffer;       // Прожекторы

	// Текстура-заглушка (используется когда текстура не загружена)
	veekay::graphics::Texture* missing_texture;
	VkSampler missing_texture_sampler;

	// Текстура lenna.png
	veekay::graphics::Texture* lenna_texture;
	VkSampler lenna_sampler;
}

// ============================================================================
// ВСПОМОГАТЕЛЬНЫЕ ФУНКЦИИ
// ============================================================================

// Конвертация градусов в радианы
float toRadians(float degrees) {
	return degrees * float(M_PI) / 180.0f;
}

// Умножение матрицы 4x4 на вектор 4D (для трансформации векторов)
veekay::vec4 multiply_mat4_vec4(const veekay::mat4& m, const veekay::vec4& v) {
	return veekay::vec4{
		m.elements[0][0] * v.x + m.elements[1][0] * v.y + m.elements[2][0] * v.z + m.elements[3][0] * v.w,
		m.elements[0][1] * v.x + m.elements[1][1] * v.y + m.elements[2][1] * v.z + m.elements[3][1] * v.w,
		m.elements[0][2] * v.x + m.elements[1][2] * v.y + m.elements[2][2] * v.z + m.elements[3][2] * v.w,
		m.elements[0][3] * v.x + m.elements[1][3] * v.y + m.elements[2][3] * v.z + m.elements[3][3] * v.w
	};
}

// Расчет матрицы модели из трансформации (масштаб -> поворот -> перемещение)
veekay::mat4 Transform::matrix() const {
	// Матрица масштабирования
	auto scale_mat = veekay::mat4::scaling(scale);
	
	// Матрицы поворота для каждой оси
	auto rot_x = veekay::mat4::rotation(veekay::vec3{1.0f, 0.0f, 0.0f}, toRadians(rotation.x));
	auto rot_y = veekay::mat4::rotation(veekay::vec3{0.0f, 1.0f, 0.0f}, toRadians(rotation.y));
	auto rot_z = veekay::mat4::rotation(veekay::vec3{0.0f, 0.0f, 1.0f}, toRadians(rotation.z));
	
	// Комбинируем повороты (Z * Y * X)
	auto rotation_mat = rot_z * rot_y * rot_x;
	
	// Матрица перемещения
	auto translation_mat = veekay::mat4::translation(position);
	
	// Итоговая матрица: Scale * Rotation * Translation
	return scale_mat * rotation_mat * translation_mat;
}

// Расчет только матрицы вращения (без масштаба и перемещения)
veekay::mat4 Transform::rotation_matrix() const {
	auto rot_x = veekay::mat4::rotation(veekay::vec3{1.0f, 0.0f, 0.0f}, toRadians(rotation.x));
	auto rot_y = veekay::mat4::rotation(veekay::vec3{0.0f, 1.0f, 0.0f}, toRadians(rotation.y));
	auto rot_z = veekay::mat4::rotation(veekay::vec3{0.0f, 0.0f, 1.0f}, toRadians(rotation.z));
	
	return rot_z * rot_y * rot_x;
}

// Расчет матрицы вида камеры (обычный режим)
veekay::mat4 Camera::view() const {
	// Матрицы поворота (отрицательные углы для инверсии)
	veekay::mat4 rot_x = veekay::mat4::rotation(veekay::vec3{1.0f, 0.0f, 0.0f}, -toRadians(rotation.x));
	veekay::mat4 rot_y = veekay::mat4::rotation(veekay::vec3{0.0f, 1.0f, 0.0f}, -toRadians(rotation.y));
	veekay::mat4 rot_z = veekay::mat4::rotation(veekay::vec3{0.0f, 0.0f, 1.0f}, -toRadians(rotation.z));

	// Комбинируем повороты
	veekay::mat4 rotation_matrix = rot_y * rot_x * rot_z;
	
	// Инверсия позиции
	veekay::mat4 translation_matrix = veekay::mat4::translation(-position);

	// Матрица вида: Translation * Rotation
	return translation_matrix * rotation_matrix;
}

// Расчет матрицы вида камеры (режим Look-At)
veekay::mat4 Camera::lookAt_view() const {
	// Вектор направления от камеры к цели
	veekay::vec3 forward = target_position - camera.position;
	forward = veekay::vec3::normalized(forward);

	// Мировая ось вверх
	veekay::vec3 up = {0.0f, 1.0f, 0.0f};

	// Правый вектор (векторное произведение up × forward)
	veekay::vec3 right = veekay::vec3::cross(up, forward);
	right = veekay::vec3::normalized(right);

	// Новая ось вверх (forward × right)
	up = veekay::vec3::cross(forward, right);
	up = veekay::vec3::normalized(up);

	// Собираем матрицу поворота
	veekay::mat4 r_matrix = veekay::mat4::identity();
	r_matrix.elements[0][0] = right.x;
	r_matrix.elements[1][0] = right.y;
	r_matrix.elements[2][0] = right.z;
	
	r_matrix.elements[0][1] = up.x;
	r_matrix.elements[1][1] = up.y;
	r_matrix.elements[2][1] = up.z;
	
	r_matrix.elements[0][2] = forward.x;
	r_matrix.elements[1][2] = forward.y;
	r_matrix.elements[2][2] = forward.z;

	// Матрица перемещения
	veekay::mat4 translation_matrix = veekay::mat4::translation(-camera.position);

	return translation_matrix * r_matrix;
}

// Расчет матрицы вид-проекция
veekay::mat4 Camera::view_projection(float aspect_ratio) const {
	// Матрица перспективной проекции
	auto projection = veekay::mat4::projection(fov, aspect_ratio, near_plane, far_plane);

	// Выбираем режим вида (Look-At или обычный)
	if(LookAt == true)
		return lookAt_view() * projection;
	else
		return view() * projection;
}

// Загрузка скомпилированного шейдера из файла
VkShaderModule loadShaderModule(const char* path) {
	// Открываем файл в бинарном режиме
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	size_t size = file.tellg();
	std::vector<uint32_t> buffer(size / sizeof(uint32_t));
	file.seekg(0);
	file.read(reinterpret_cast<char*>(buffer.data()), size);
	file.close();

	// Создаем модуль шейдера Vulkan
	VkShaderModuleCreateInfo info{
		.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		.codeSize = size,
		.pCode = buffer.data(),
	};

	VkShaderModule result;
	if (vkCreateShaderModule(veekay::app.vk_device, &info, nullptr, &result) != VK_SUCCESS) {
		return nullptr;
	}

	return result;
}

// ============================================================================
// ФУНКЦИЯ ЗАГРУЗКИ ИЗОБРАЖЕНИЯ ИЗ ФАЙЛА
// ============================================================================

// Загрузка PNG изображения с помощью lodepng
bool loadImageFromFile(const char* path, std::vector<unsigned char>& pixels, 
                       unsigned int& width, unsigned int& height) {
	// Загружаем изображение из файла (в формате RGBA)
	unsigned error = lodepng::decode(pixels, width, height, path);
	
	if (error) {
		std::cerr << "Failed to load image: " << path << std::endl;
		std::cerr << "Error: " << lodepng_error_text(error) << std::endl;
		return false;
	}
	
	std::cout << "Successfully loaded image: " << path << std::endl;
	std::cout << "Size: " << width << "x" << height << std::endl;
	
	return true;
}

// ============================================================================
// ИНИЦИАЛИЗАЦИЯ
// ============================================================================

void initialize(VkCommandBuffer cmd) {
	VkDevice& device = veekay::app.vk_device;
	VkPhysicalDevice& physical_device = veekay::app.vk_physical_device;

	{ // Создание графического конвейера (pipeline)
		// Загружаем шейдеры
		vertex_shader_module = loadShaderModule("./shaders/shader.vert.spv");
		if (!vertex_shader_module) {
			std::cerr << "Failed to load Vulkan vertex shader from file\n";
			veekay::app.running = false;
			return;
		}

		fragment_shader_module = loadShaderModule("./shaders/shader.frag.spv");
		if (!fragment_shader_module) {
			std::cerr << "Failed to load Vulkan fragment shader from file\n";
			veekay::app.running = false;
			return;
		}

		VkPipelineShaderStageCreateInfo stage_infos[2];

		// Стадия вершинного шейдера
		stage_infos[0] = VkPipelineShaderStageCreateInfo{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			.stage = VK_SHADER_STAGE_VERTEX_BIT,
			.module = vertex_shader_module,
			.pName = "main",  // Точка входа в шейдер
		};

		// Стадия фрагментного шейдера
		stage_infos[1] = VkPipelineShaderStageCreateInfo{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			.stage = VK_SHADER_STAGE_FRAGMENT_BIT,
			.module = fragment_shader_module,
			.pName = "main",  // Точка входа в шейдер
		};

		// Описание формата вершин (сколько байт занимает одна вершина)
		VkVertexInputBindingDescription buffer_binding{
			.binding = 0,
			.stride = sizeof(Vertex),
			.inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
		};

		// Объявление атрибутов вершины (позиция, нормаль, UV)
		VkVertexInputAttributeDescription attributes[] = {
			{
				.location = 0,  // Первый атрибут (position)
				.binding = 0,   // Из первого буфера вершин
				.format = VK_FORMAT_R32G32B32_SFLOAT,  // 3 float компонента
				.offset = offsetof(Vertex, position),
			},
			{
				.location = 1,  // Второй атрибут (normal)
				.binding = 0,
				.format = VK_FORMAT_R32G32B32_SFLOAT,
				.offset = offsetof(Vertex, normal),
			},
			{
				.location = 2,  // Третий атрибут (uv)
				.binding = 0,
				.format = VK_FORMAT_R32G32_SFLOAT,  // 2 float компонента
				.offset = offsetof(Vertex, uv),
			},
		};

		// Описание входных данных конвейера
		VkPipelineVertexInputStateCreateInfo input_state_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
			.vertexBindingDescriptionCount = 1,
			.pVertexBindingDescriptions = &buffer_binding,
			.vertexAttributeDescriptionCount = sizeof(attributes) / sizeof(attributes[0]),
			.pVertexAttributeDescriptions = attributes,
		};

		// Режим сборки примитивов (каждые 3 вершины = треугольник)
		VkPipelineInputAssemblyStateCreateInfo assembly_state_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
			.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
		};

		// Настройки растеризации
		VkPipelineRasterizationStateCreateInfo raster_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
			.polygonMode = VK_POLYGON_MODE_FILL,      // Заливка треугольников
			.cullMode = VK_CULL_MODE_BACK_BIT,        // Отсечение задних граней
			.frontFace = VK_FRONT_FACE_CLOCKWISE,     // Порядок вершин по часовой стрелке
			.lineWidth = 1.0f,
		};

		// Настройки мультисэмплинга (без сглаживания)
		VkPipelineMultisampleStateCreateInfo sample_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
			.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
			.sampleShadingEnable = false,
			.minSampleShading = 1.0f,
		};

		// Область вывода (viewport)
		VkViewport viewport{
			.x = 0.0f,
			.y = 0.0f,
			.width = static_cast<float>(veekay::app.window_width),
			.height = static_cast<float>(veekay::app.window_height),
			.minDepth = 0.0f,
			.maxDepth = 1.0f,
		};

		// Область рисования (scissor)
		VkRect2D scissor{
			.offset = {0, 0},
			.extent = {veekay::app.window_width, veekay::app.window_height},
		};

		// Настройки viewport
		VkPipelineViewportStateCreateInfo viewport_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
			.viewportCount = 1,
			.pViewports = &viewport,
			.scissorCount = 1,
			.pScissors = &scissor,
		};

		// Настройки теста глубины (Z-буфер)
		VkPipelineDepthStencilStateCreateInfo depth_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
			.depthTestEnable = true,                      // Включить тест глубины
			.depthWriteEnable = true,                     // Записывать глубину
			.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL,  // Условие прохождения теста
		};

		// Настройки записи цвета
		VkPipelineColorBlendAttachmentState attachment_info{
			.colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
			                  VK_COLOR_COMPONENT_G_BIT |
			                  VK_COLOR_COMPONENT_B_BIT |
			                  VK_COLOR_COMPONENT_A_BIT,
		};

		// Настройки смешивания цветов (без смешивания)
		VkPipelineColorBlendStateCreateInfo blend_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
			.logicOpEnable = false,
			.logicOp = VK_LOGIC_OP_COPY,
			.attachmentCount = 1,
			.pAttachments = &attachment_info
		};

		// Создание пула дескрипторов
		{
			VkDescriptorPoolSize pools[] = {
				{
					.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
					.descriptorCount = 8,
				},
				{
					.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
					.descriptorCount = 8,
				},
				{
					.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
					.descriptorCount = 8,
				},
				{
					.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
					.descriptorCount = 8,
				}
			};
			
			VkDescriptorPoolCreateInfo info{
				.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
				.maxSets = 1,
				.poolSizeCount = sizeof(pools) / sizeof(pools[0]),
				.pPoolSizes = pools,
			};

			if (vkCreateDescriptorPool(device, &info, nullptr, &descriptor_pool) != VK_SUCCESS) {
				std::cerr << "Failed to create Vulkan descriptor pool\n";
				veekay::app.running = false;
				return;
			}
		}

		// Создание лейаута дескрипторов (какие данные передаются в шейдеры)
		{
			VkDescriptorSetLayoutBinding bindings[] = {
				{
					.binding = 0,  // Данные сцены
					.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
				},
				{
					.binding = 1,  // Данные модели (динамический uniform)
					.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
				},
				{
					.binding = 2,  // Точечные источники света
					.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
				},
				{
					.binding = 3,  // Прожекторы
					.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
				},
				{
					.binding = 4,  // ТЕКСТУРА (combined image sampler)
					.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
				},
			};

			VkDescriptorSetLayoutCreateInfo info{
				.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
				.bindingCount = sizeof(bindings) / sizeof(bindings[0]),
				.pBindings = bindings,
			};

			if (vkCreateDescriptorSetLayout(device, &info, nullptr, &descriptor_set_layout) != VK_SUCCESS) {
				std::cerr << "Failed to create Vulkan descriptor set layout\n";
				veekay::app.running = false;
				return;
			}
		}

		// Выделение набора дескрипторов
		{
			VkDescriptorSetAllocateInfo info{
				.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
				.descriptorPool = descriptor_pool,
				.descriptorSetCount = 1,
				.pSetLayouts = &descriptor_set_layout,
			};

			if (vkAllocateDescriptorSets(device, &info, &descriptor_set) != VK_SUCCESS) {
				std::cerr << "Failed to create Vulkan descriptor set\n";
				veekay::app.running = false;
				return;
			}
		}

		// Создание лейаута конвейера
		VkPipelineLayoutCreateInfo layout_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
			.setLayoutCount = 1,
			.pSetLayouts = &descriptor_set_layout,
		};

		if (vkCreatePipelineLayout(device, &layout_info, nullptr, &pipeline_layout) != VK_SUCCESS) {
			std::cerr << "Failed to create Vulkan pipeline layout\n";
			veekay::app.running = false;
			return;
		}
		
		// Создание графического конвейера
		VkGraphicsPipelineCreateInfo info{
			.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
			.stageCount = 2,
			.pStages = stage_infos,
			.pVertexInputState = &input_state_info,
			.pInputAssemblyState = &assembly_state_info,
			.pViewportState = &viewport_info,
			.pRasterizationState = &raster_info,
			.pMultisampleState = &sample_info,
			.pDepthStencilState = &depth_info,
			.pColorBlendState = &blend_info,
			.layout = pipeline_layout,
			.renderPass = veekay::app.vk_render_pass,
		};

		if (vkCreateGraphicsPipelines(device, nullptr, 1, &info, nullptr, &pipeline) != VK_SUCCESS) {
			std::cerr << "Failed to create Vulkan pipeline\n";
			veekay::app.running = false;
			return;
		}
	}

	// Создание uniform-буферов
	scene_uniforms_buffer = new veekay::graphics::Buffer(
		sizeof(SceneUniforms),
		nullptr,
		VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);

	model_uniforms_buffer = new veekay::graphics::Buffer(
		max_models * veekay::graphics::Buffer::structureAlignment(sizeof(ModelUniforms)),
		nullptr,
		VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
	
	// Создание storage-буферов для источников света
	point_lights_buffer = new veekay::graphics::Buffer(
		16 + sizeof(PointLight) * 8,  // Количество + массив источников
		nullptr,
		VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

	spotlights_buffer = new veekay::graphics::Buffer(
		16 + sizeof(Spotlight) * 4,  // Количество + массив прожекторов
		nullptr,
		VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

	// Создание текстуры-заглушки
	{
		VkSamplerCreateInfo info{
			.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
			.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		};

		if (vkCreateSampler(device, &info, nullptr, &missing_texture_sampler) != VK_SUCCESS) {
			std::cerr << "Failed to create Vulkan texture sampler\n";
			veekay::app.running = false;
			return;
		}

		// Черно-фиолетовая шахматная текстура 2x2
		uint32_t pixels[] = {
			0xff000000, 0xffff00ff,
			0xffff00ff, 0xff000000,
		};

		missing_texture = new veekay::graphics::Texture(cmd, 2, 2,
		                                                VK_FORMAT_B8G8R8A8_UNORM,
		                                                pixels);
	}

	// ============================================================================
	// ЗАГРУЗКА ТЕКСТУРЫ LENNA.PNG
	// ============================================================================
	{
		// Загружаем изображение из файла
		std::vector<unsigned char> pixels;
		unsigned int width, height;
		
		if (loadImageFromFile("./assets/lenna.png", pixels, width, height)) {
			// Создаем текстуру из загруженного изображения
			lenna_texture = new veekay::graphics::Texture(
				cmd, 
				width, 
				height,
				VK_FORMAT_R8G8B8A8_UNORM,  // RGBA формат
				pixels.data()
			);
			
			// Создаем сэмплер с разумными параметрами (ПРАВИЛЬНЫЙ ПОРЯДОК ПОЛЕЙ)
			VkSamplerCreateInfo sampler_info{
				.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
				.pNext = nullptr,
				.flags = 0,
				
				// Фильтрация при увеличении и уменьшении (линейная интерполяция)
				.magFilter = VK_FILTER_LINEAR,
				.minFilter = VK_FILTER_LINEAR,
				
				// Mipmap режим
				.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
				
				// Режим адресации (повторение текстуры)
				.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT,
				.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT,
				.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
				
				// Mipmap параметры
				.mipLodBias = 0.0f,
				
				// Анизотропная фильтрация (для улучшения качества при углах)
				.anisotropyEnable = VK_TRUE,
				.maxAnisotropy = 16.0f,
				
				// Сравнение (не используется)
				.compareEnable = VK_FALSE,
				.compareOp = VK_COMPARE_OP_ALWAYS,
				
				// LOD пределы
				.minLod = 0.0f,
				.maxLod = VK_LOD_CLAMP_NONE,
				
				// Граничный цвет (не используется при REPEAT)
				.borderColor = VK_BORDER_COLOR_INT_OPAQUE_BLACK,
				
				// Используем нормализованные координаты [0, 1]
				.unnormalizedCoordinates = VK_FALSE,
			};
			
			if (vkCreateSampler(device, &sampler_info, nullptr, &lenna_sampler) != VK_SUCCESS) {
				std::cerr << "Failed to create lenna texture sampler\n";
				veekay::app.running = false;
				return;
			}
			
			std::cout << "Lenna texture loaded and sampler created successfully!" << std::endl;
		} else {
			// Если не удалось загрузить, используем заглушку
			std::cerr << "Failed to load lenna.png, using missing texture" << std::endl;
			lenna_texture = missing_texture;
			lenna_sampler = missing_texture_sampler;
		}
	}

	// Связываем буферы и текстуры с дескрипторами
	{
		VkDescriptorBufferInfo buffer_infos[] = {
			{
				.buffer = scene_uniforms_buffer->buffer,
				.offset = 0,
				.range = sizeof(SceneUniforms),
			},
			{
				.buffer = model_uniforms_buffer->buffer,
				.offset = 0,
				.range = sizeof(ModelUniforms),
			},
			{
				.buffer = point_lights_buffer->buffer,
				.offset = 0,
				.range = VK_WHOLE_SIZE,
			},
			{
				.buffer = spotlights_buffer->buffer,
				.offset = 0,
				.range = VK_WHOLE_SIZE,
			},
		};

		// Дескриптор текстуры (combined image sampler)
		VkDescriptorImageInfo image_info{
			.sampler = lenna_sampler,
			.imageView = lenna_texture->view,
			.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		};

		VkWriteDescriptorSet write_infos[] = {
			{
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = descriptor_set,
				.dstBinding = 0,
				.dstArrayElement = 0,
				.descriptorCount = 1,
				.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
				.pBufferInfo = &buffer_infos[0],
			},
			{
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = descriptor_set,
				.dstBinding = 1,
				.dstArrayElement = 0,
				.descriptorCount = 1,
				.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
				.pBufferInfo = &buffer_infos[1],
			},
			{
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = descriptor_set,
				.dstBinding = 2,
				.dstArrayElement = 0,
				.descriptorCount = 1,
				.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
				.pBufferInfo = &buffer_infos[2],
			},
			{
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = descriptor_set,
				.dstBinding = 3,
				.dstArrayElement = 0,
				.descriptorCount = 1,
				.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
				.pBufferInfo = &buffer_infos[3],
			},
			{
				// ПРИВЯЗКА ТЕКСТУРЫ К НАБОРУ ДЕСКРИПТОРОВ (binding = 4)
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = descriptor_set,
				.dstBinding = 4,
				.dstArrayElement = 0,
				.descriptorCount = 1,
				.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
				.pImageInfo = &image_info,
			},
		};

		vkUpdateDescriptorSets(device, sizeof(write_infos) / sizeof(write_infos[0]),
		                       write_infos, 0, nullptr);
	}

	// ============================================================================
	// СОЗДАНИЕ ОБЪЕКТОВ СЦЕНЫ
	// ============================================================================
	
	// Плоскость (пол)
    Plane({1.0f, 0.0f, 1.0f}, Standart, "Plane1");

    // Три объекта (два вращающихся куба и вращающийся шар-МАЯК С ТЕКСТУРОЙ)
    Cube({-2.0f, -0.5f, -1.5f}, TexturedMaterial, "Cube1", {2.0f, 1.0f, 1.0f});  // ТЕКСТУРИРОВАННЫЙ пульсирующий куб
    Sphere({1.5f, -0.5f, -0.5f}, 0.5f, TexturedMaterial, "Lighthouse");          // МАЯК С ТЕКСТУРОЙ LENNA (перевернутой)
    Cube({0.0f, -0.5f, 1.0f}, MediumRed, "Cube3");                               // Вращающийся куб

    // Три статичных шара
    Sphere({-2.0f, -0.5f, 3.0f}, 0.5f, YellowShiny, "Sphere2");  // Статичный шар 1
    Sphere({0.0f, -0.5f, 3.0f}, 0.5f, YellowShiny, "Sphere3");   // Статичный шар 2
    Sphere({2.0f, -0.5f, 3.0f}, 0.5f, YellowShiny, "Sphere4");   // Статичный шар 3
}

// ============================================================================
// ОЧИСТКА РЕСУРСОВ
// ============================================================================

void shutdown() {
	VkDevice& device = veekay::app.vk_device;

	// Уничтожаем сэмплеры и текстуры
	if (lenna_sampler != missing_texture_sampler) {
		vkDestroySampler(device, lenna_sampler, nullptr);
	}
	if (lenna_texture != missing_texture) {
		delete lenna_texture;
	}
	
	vkDestroySampler(device, missing_texture_sampler, nullptr);
	delete missing_texture;

	// Освобождаем буферы всех моделей
	for(auto model : models)
	{
		delete model.mesh.index_buffer;
		delete model.mesh.vertex_buffer;
	}

	// Освобождаем uniform и storage буферы
	delete spotlights_buffer;
	delete point_lights_buffer;
	delete model_uniforms_buffer;
	delete scene_uniforms_buffer;

	// Уничтожаем Vulkan объекты
	vkDestroyDescriptorSetLayout(device, descriptor_set_layout, nullptr);
	vkDestroyDescriptorPool(device, descriptor_pool, nullptr);

	vkDestroyPipeline(device, pipeline, nullptr);
	vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
	vkDestroyShaderModule(device, fragment_shader_module, nullptr);
	vkDestroyShaderModule(device, vertex_shader_module, nullptr);
}

// ============================================================================
// ПАРАМЕТРЫ ОСВЕЩЕНИЯ И АНИМАЦИИ
// ============================================================================

namespace {
	LightingData lighting_params{};       // Параметры освещения сцены
	uint32_t point_light_count = 1;       // Количество точечных источников
	PointLight point_lights[8];           // Массив точечных источников (макс. 8)
	uint32_t spotlight_count = 1;         // Количество прожекторов
	Spotlight spotlights[4];              // Массив прожекторов (макс. 4)
	
	// Параметры пульсации зеленого параллелепипеда
	float pulse_speed = 1.0f;             // Скорость пульсации (циклов в секунду)
	float pulse_min_scale = 0.5f;         // Минимальный масштаб
	float pulse_max_scale = 1.5f;         // Максимальный масштаб
	float pulse_time = 0.0f;              // Накопленное время для пульсации
	bool pulse_enabled = true;            // Включена ли пульсация
}

// ============================================================================
// ОБНОВЛЕНИЕ СЦЕНЫ (КАЖДЫЙ КАДР)
// ============================================================================

void update(double time) {
	static int selectedModelIndex = 0;  // Индекс выбранной модели для Look-At
	static bool first = false;           // Флаг первой инициализации
	static double prev_time = time;      // Время предыдущего кадра

	// Расчет времени кадра (delta time)
	double dt = time - prev_time;
	prev_time = time;
	if (dt < 0.0) {
		dt = 0.0;
	}

	// ============================================================================
	// ИНТЕРФЕЙС УПРАВЛЕНИЯ (ImGui)
	// ============================================================================
	
	ImGui::Begin("Controls:");
	
	// Управление камерой
	ImGui::DragFloat3("Camera pos", reinterpret_cast<float *>(&camera.position));
	ImGui::DragFloat3("Camera rot", reinterpret_cast<float *>(&camera.rotation));
	ImGui::InputFloat3("Camera target pos", reinterpret_cast<float *>(&models[selectedModelIndex].transform.position));
	ImGui::Checkbox("Look-at mode", &camera.LookAt);
	
	// Выбор цели для Look-At режима
	if (camera.LookAt && !models.empty()) {
		ImGui::Text("Target:");
		if (ImGui::BeginCombo("##CameraTarget", ("Model " + models[selectedModelIndex].title).c_str())) {
			for (size_t i = 0; i < models.size(); ++i) {
				bool isSelected = (selectedModelIndex == (int)i);
				if (ImGui::Selectable(("Model " + models[i].title).c_str(), isSelected)) {
					selectedModelIndex = (int)i;
				}
			}
			ImGui::EndCombo();
		}
	}

	ImGui::Separator();
	
	// Настройка рассеянного освещения
	ImGui::Text("Ambient Light");
	ImGui::ColorEdit3("Ambient Color", &lighting_params.ambient_color.x);
	
	ImGui::Separator();
	
	// Настройка направленного света
	ImGui::Text("Directional Light");
	ImGui::DragFloat3("Direction", &lighting_params.directional_light.direction.x, 0.01f, -1.0f, 1.0f);
	ImGui::ColorEdit3("Directional Color", &lighting_params.directional_light.color.x);
	
	ImGui::Separator();
	
	// Настройка точечных источников света
	ImGui::Text("Point Lights");
	int point_count_int = int(point_light_count);
	if (ImGui::DragInt("Point Light Count", &point_count_int, 1.0f, 0, 8)) {
		point_light_count = uint32_t(std::max(0, std::min(8, point_count_int)));
	}
	for (uint32_t i = 0; i < point_light_count && i < 8; i++) {
		ImGui::PushID(int(i));
		ImGui::Text("Point Light %u", i);
		ImGui::DragFloat3("Position", &point_lights[i].position.x, 0.1f);
		ImGui::ColorEdit3("Color", &point_lights[i].color.x);
		ImGui::PopID();
	}
	
	ImGui::Separator();
	
	// Настройка прожекторов
	ImGui::Text("Spotlights (Lighthouse is Spotlight 0)");
	int spot_count_int = int(spotlight_count);
	if (ImGui::DragInt("Spotlight Count", &spot_count_int, 1.0f, 1, 4)) {  // Минимум 1 (маяк)
		uint32_t old_count = spotlight_count;
		spotlight_count = uint32_t(std::max(1, std::min(4, spot_count_int)));

		// Инициализация новых прожекторов
		for (uint32_t i = old_count; i < spotlight_count; ++i) {
			if (i >= 4) break;

			spotlights[i].position = veekay::vec4{0.0f, 0.0f, 0.0f, 0.0f};
			spotlights[i].direction = veekay::vec4{0.0f, 0.0f, -1.0f, 0.0f};
			spotlights[i].color = veekay::vec4{1.0f, 1.0f, 1.0f, 0.0f};
			spotlights[i].cone_angles = veekay::vec4{
				std::cos(toRadians(20.0f)),  // Внутренний угол
				std::cos(toRadians(25.0f)),  // Внешний угол
				0.0f, 0.0f
			};
		}
	}
	for (uint32_t i = 0; i < spotlight_count && i < 4; i++) {
		ImGui::PushID(int(i + 8));
		if (i == 0) {
			ImGui::Text("Spotlight %u (Lighthouse - Auto-controlled)", i);
		} else {
			ImGui::Text("Spotlight %u", i);
			ImGui::DragFloat3("Position", &spotlights[i].position.x, 0.1f);
			ImGui::DragFloat3("Direction", &spotlights[i].direction.x, 0.01f, -1.0f, 1.0f);
			ImGui::ColorEdit3("Color", &spotlights[i].color.x);
			
			// Углы конуса (в градусах для удобства)
			float inner_deg = std::acos(spotlights[i].cone_angles.x) * 180.0f / float(M_PI);
			float outer_deg = std::acos(spotlights[i].cone_angles.y) * 180.0f / float(M_PI);
			if (ImGui::DragFloat("Inner Angle (deg)", &inner_deg, 1.0f, 0.0f, 90.0f)) {
				spotlights[i].cone_angles.x = std::cos(inner_deg * float(M_PI) / 180.0f);
			}
			if (ImGui::DragFloat("Outer Angle (deg)", &outer_deg, 1.0f, 0.0f, 90.0f)) {
				spotlights[i].cone_angles.y = std::cos(outer_deg * float(M_PI) / 180.0f);
			}
		}
		ImGui::PopID();
	}
	
	ImGui::Separator();
	
	// Управление пульсацией зеленого параллелепипеда
	ImGui::Text("Green Cube Pulsation");
	ImGui::Checkbox("Enable Pulsation", &pulse_enabled);
	
	if (pulse_enabled) {
		ImGui::SliderFloat("Pulse Speed", &pulse_speed, 0.1f, 5.0f, "%.2f cycles/sec");
		ImGui::SliderFloat("Min Scale", &pulse_min_scale, 0.1f, 1.0f, "%.2f");
		ImGui::SliderFloat("Max Scale", &pulse_max_scale, 1.0f, 3.0f, "%.2f");
		
		if (ImGui::Button("Reset Pulsation Settings")) {
			pulse_speed = 1.0f;
			pulse_min_scale = 0.5f;
			pulse_max_scale = 1.5f;
			pulse_time = 0.0f;
		}
	}
	
	ImGui::End();

	// ============================================================================
	// УПРАВЛЕНИЕ КАМЕРОЙ (КЛАВИАТУРА И МЫШЬ)
	// ============================================================================
	
	if (!ImGui::IsWindowHovered()) {
		using namespace veekay::input;

		if (mouse::isButtonDown(mouse::Button::left)) {
			const float move_speed = 2.5f;  // Скорость перемещения (единиц в секунду)

			// Получаем векторы направления камеры
			auto view = (camera.LookAt) ? camera.lookAt_view() : camera.view();
			veekay::vec3 right = {view[0][0], view[1][0], view[2][0]};   // Вправо
			veekay::vec3 up    = {view[0][1], view[1][1], view[2][1]};   // Вверх
			veekay::vec3 front = {-view[0][2], -view[1][2], -view[2][2]};  // Вперед

			// Управление поворотом камеры мышью (только в обычном режиме)
			if(!camera.LookAt){
				auto delta = mouse::cursorDelta();
				camera.rotation.y += delta.x * 0.2f;  // Поворот по горизонтали (yaw)
				camera.rotation.x -= delta.y * 0.2f;  // Поворот по вертикали (pitch)
			} else {
				// В режиме Look-At обновляем целевую позицию
				camera.target_position = models[selectedModelIndex].transform.position;
			}

			// Управление перемещением клавишами WASD + Q/Z
			if (keyboard::isKeyDown(keyboard::Key::w))
				camera.position -= front * (move_speed * float(dt));

			if (keyboard::isKeyDown(keyboard::Key::s))
				camera.position += front * (move_speed * float(dt));

			if (keyboard::isKeyDown(keyboard::Key::d))
				camera.position += right * (move_speed * float(dt));

			if (keyboard::isKeyDown(keyboard::Key::a))
				camera.position -= right * (move_speed * float(dt));

			if (keyboard::isKeyDown(keyboard::Key::q))
				camera.position -= up * (move_speed * float(dt));

			if (keyboard::isKeyDown(keyboard::Key::z))
				camera.position += up * (move_speed * float(dt));
		}
	}

	float aspect_ratio = float(veekay::app.window_width) / float(veekay::app.window_height);

	// ============================================================================
	// ИНИЦИАЛИЗАЦИЯ ИСТОЧНИКОВ СВЕТА (ОДИН РАЗ)
	// ============================================================================
	
	if (!first) {
		// Рассеянное освещение
		lighting_params.ambient_color = veekay::vec4{0.1f, 0.1f, 0.1f, 0.0f};
		
		// Направленный свет (сверху вниз)
		veekay::vec3 dir = veekay::vec3::normalized(veekay::vec3{0.0f, -1.0f, 0.0f});
		lighting_params.directional_light.direction = veekay::vec4{dir.x, dir.y, dir.z, 0.0f};
		lighting_params.directional_light.color = veekay::vec4{0.8f, 0.8f, 0.7f, 0.0f};
		
		// Точечный свет (в центре)
		point_light_count = 1;
		point_lights[0].position = veekay::vec4{0.0f, -0.5f, 0.0f, 0.0f};
		point_lights[0].color = veekay::vec4{1.0f, 1.0f, 1.0f, 0.0f};
		
		// Прожектор маяка (будет обновляться автоматически)
		spotlight_count = 1;
		spotlights[0].color = veekay::vec4{1.0f, 1.0f, 0.8f, 0.0f};  // Теплый белый свет
		spotlights[0].cone_angles = veekay::vec4{
			std::cos(toRadians(15.0f)),  // Внутренний угол
			std::cos(toRadians(25.0f)),  // Внешний угол
			0.0f,
			0.0f
		};
		
		first = true;
	}
	
	// Нормализация направления направленного света
	veekay::vec3 dir = veekay::vec3::normalized(veekay::vec3{
		lighting_params.directional_light.direction.x,
		lighting_params.directional_light.direction.y,
		lighting_params.directional_light.direction.z
	});
	lighting_params.directional_light.direction = veekay::vec4{dir.x, dir.y, dir.z, 0.0f};
	
	// ============================================================================
	// ОБНОВЛЕНИЕ ПРОЖЕКТОРА МАЯКА
	// ============================================================================
	
	// Индекс маяка в массиве моделей (models[2] - это Lighthouse)
	const int lighthouse_index = 2;
	Model& lighthouse = models[lighthouse_index];
	
	// Локальная позиция прожектора относительно центра маяка
	// Прожектор находится на "боку" маяка (смещен по оси X)
	veekay::vec3 local_spotlight_offset = {0.5f, 0.0f, 0.0f};  // На поверхности сферы радиусом 0.5
	
	// Локальное направление прожектора (направлен вдоль оси X)
	veekay::vec3 local_spotlight_direction = {1.0f, 0.0f, 0.0f};
	
	// Получаем матрицу вращения маяка
	veekay::mat4 rotation_mat = lighthouse.transform.rotation_matrix();
	
	// Применяем вращение к локальному смещению прожектора
	veekay::vec4 rotated_offset = multiply_mat4_vec4(rotation_mat, veekay::vec4{
		local_spotlight_offset.x,
		local_spotlight_offset.y,
		local_spotlight_offset.z,
		0.0f  // Вектор направления (не точка)
	});
	
	// Применяем вращение к локальному направлению прожектора
	veekay::vec4 rotated_direction = multiply_mat4_vec4(rotation_mat, veekay::vec4{
		local_spotlight_direction.x,
		local_spotlight_direction.y,
		local_spotlight_direction.z,
		0.0f  // Вектор направления (не точка)
	});
	
	// Вычисляем мировую позицию прожектора
	veekay::vec3 world_spotlight_position = lighthouse.transform.position + veekay::vec3{
		rotated_offset.x,
		rotated_offset.y,
		rotated_offset.z
	};
	
	// Нормализуем направление и обновляем прожектор
	veekay::vec3 world_spotlight_direction = veekay::vec3::normalized(veekay::vec3{
		rotated_direction.x,
		rotated_direction.y,
		rotated_direction.z
	});
	
	// Обновляем параметры прожектора маяка (индекс 0)
	spotlights[0].position = veekay::vec4{
		world_spotlight_position.x,
		world_spotlight_position.y,
		world_spotlight_position.z,
		0.0f
	};
	
	spotlights[0].direction = veekay::vec4{
		world_spotlight_direction.x,
		world_spotlight_direction.y,
		world_spotlight_direction.z,
		0.0f
	};
	
	// Нормализация направлений остальных прожекторов
	for (uint32_t i = 1; i < spotlight_count && i < 4; i++) {
		veekay::vec3 spot_dir = veekay::vec3::normalized(veekay::vec3{
			spotlights[i].direction.x,
			spotlights[i].direction.y,
			spotlights[i].direction.z
		});
		spotlights[i].direction = veekay::vec4{spot_dir.x, spot_dir.y, spot_dir.z, 0.0f};
	}

	// ============================================================================
	// ОБНОВЛЕНИЕ UNIFORM-БУФЕРОВ
	// ============================================================================
	
	// Данные сцены
	SceneUniforms scene_uniforms{
		.view_projection = camera.view_projection(aspect_ratio),
		.camera_position = veekay::vec4{camera.position.x, camera.position.y, camera.position.z, 0.0f},
		.lighting = lighting_params,
	};

	// Данные моделей
	std::vector<ModelUniforms> model_uniforms(models.size());
	for (size_t i = 0, n = models.size(); i < n; ++i) {
		const Model& model = models[i];
		ModelUniforms& uniforms = model_uniforms[i];

		uniforms.model = model.transform.matrix();
		uniforms.albedo_color = veekay::vec4{model.material.albedo_color.x, model.material.albedo_color.y, model.material.albedo_color.z, 0.0f};
		uniforms.specular_color = veekay::vec4{model.material.specular_color.x, model.material.specular_color.y, model.material.specular_color.z, 0.0f};
		uniforms.material = veekay::vec4{
			model.material.shininess, 
			model.material.use_texture ? 1.0f : 0.0f,  // Флаг использования текстуры
			0.0f, 
			0.0f
		};
	}

	// Копируем данные в буферы
	*(SceneUniforms*)scene_uniforms_buffer->mapped_region = scene_uniforms;

	const size_t alignment =
		veekay::graphics::Buffer::structureAlignment(sizeof(ModelUniforms));

	for (size_t i = 0, n = model_uniforms.size(); i < n; ++i) {
		const ModelUniforms& uniforms = model_uniforms[i];

		char* const pointer = static_cast<char*>(model_uniforms_buffer->mapped_region) + i * alignment;
		*reinterpret_cast<ModelUniforms*>(pointer) = uniforms;
	}

	// Копируем данные точечных источников света в SSBO
	{
		uint32_t* count_ptr = static_cast<uint32_t*>(point_lights_buffer->mapped_region);
		*count_ptr = point_light_count;
		
		PointLight* lights_ptr = reinterpret_cast<PointLight*>(
			static_cast<char*>(point_lights_buffer->mapped_region) + 16);
		for (uint32_t i = 0; i < point_light_count && i < 8; i++) {
			lights_ptr[i] = point_lights[i];
		}
	}
	
	// Копируем данные прожекторов в SSBO
	{
		uint32_t* count_ptr = static_cast<uint32_t*>(spotlights_buffer->mapped_region);
		*count_ptr = spotlight_count;
		
		Spotlight* lights_ptr = reinterpret_cast<Spotlight*>(
			static_cast<char*>(spotlights_buffer->mapped_region) + 16);
		for (uint32_t i = 0; i < spotlight_count && i < 4; i++) {
			lights_ptr[i] = spotlights[i];
		}
	}

	// ============================================================================
	// АНИМАЦИЯ ВРАЩЕНИЯ И ПУЛЬСАЦИИ ОБЪЕКТОВ
	// ============================================================================
	
	const float spin_speed = 30.0f;  // Скорость вращения (градусы в секунду)
	
	// Пульсация зеленого параллелепипеда (models[1] - Cube1)
	if (pulse_enabled) {
		// Обновляем время пульсации
		pulse_time += dt * pulse_speed;
		
		// Вычисляем текущий масштаб используя синусоидальную функцию
		// sin возвращает значения от -1 до 1, преобразуем в диапазон [0, 1]
		float pulse_factor = (std::sin(pulse_time * 2.0f * M_PI) + 1.0f) / 2.0f;
		
		// Интерполируем между минимальным и максимальным масштабом
		float current_scale = pulse_min_scale + pulse_factor * (pulse_max_scale - pulse_min_scale);
		
		// Применяем масштаб к зеленому параллелепипеду
		// Сохраняем оригинальные пропорции (2.0 по X, 1.0 по Y и Z)
		models[1].transform.scale = veekay::vec3{
			2.0f * current_scale,  // X (ширина)
			1.0f * current_scale,  // Y (высота)
			1.0f * current_scale   // Z (глубина)
		};
	} else {
		// Если пульсация выключена, возвращаем оригинальный масштаб
		models[1].transform.scale = veekay::vec3{2.0f, 1.0f, 1.0f};
	}
	
	// Вращаем три объекта (индексы 1, 2, 3):
	// models[0] - Plane (не вращается)
	// models[1] - Cube1 (вращается + пульсирует)
	// models[2] - Lighthouse (МАЯК С ТЕКСТУРОЙ - вращается, прожектор прикреплен к нему)
	// models[3] - Cube3 (вращается)
	// models[4-6] - Sphere2-4 (статичные шары, не вращаются)
	
	models[1].animate_rotate({0,1,0}, dt * spin_speed);  // Вращение вокруг оси Y + пульсация
	models[2].animate_rotate({0,1,0}, dt * spin_speed);  // МАЯК С ТЕКСТУРОЙ вращается вокруг оси Y
	models[3].animate_rotate({0,1,0}, dt * spin_speed);  // Вращение вокруг оси Y
}

// ============================================================================
// РЕНДЕРИНГ СЦЕНЫ
// ============================================================================

void render(VkCommandBuffer cmd, VkFramebuffer framebuffer) {
	// Сброс командного буфера
	vkResetCommandBuffer(cmd, 0);

	// Начало записи команд рендеринга
	{
		VkCommandBufferBeginInfo info{
			.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
			.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
		};

		vkBeginCommandBuffer(cmd, &info);
	}

	// Начало рендер-прохода
	{
		VkClearValue clear_color{.color = {{0.1f, 0.1f, 0.1f, 1.0f}}};  // Темно-серый фон
		VkClearValue clear_depth{.depthStencil = {1.0f, 0}};             // Очистка Z-буфера

		VkClearValue clear_values[] = {clear_color, clear_depth};

		VkRenderPassBeginInfo info{
			.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
			.renderPass = veekay::app.vk_render_pass,
			.framebuffer = framebuffer,
			.renderArea = {
				.extent = {
					veekay::app.window_width,
					veekay::app.window_height
				},
			},
			.clearValueCount = 2,
			.pClearValues = clear_values,
		};

		vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
	}

	// Привязываем графический конвейер
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	VkDeviceSize zero_offset = 0;

	VkBuffer current_vertex_buffer = VK_NULL_HANDLE;
	VkBuffer current_index_buffer = VK_NULL_HANDLE;

	const size_t model_uniorms_alignment =
		veekay::graphics::Buffer::structureAlignment(sizeof(ModelUniforms));

	// Рендерим все модели
	for (size_t i = 0, n = models.size(); i < n; ++i) {
		const Model& model = models[i];
		const Mesh& mesh = model.mesh;

		// Привязываем буфер вершин (если изменился)
		if (current_vertex_buffer != mesh.vertex_buffer->buffer) {
			current_vertex_buffer = mesh.vertex_buffer->buffer;
			vkCmdBindVertexBuffers(cmd, 0, 1, &current_vertex_buffer, &zero_offset);
		}

		// Привязываем буфер индексов (если изменился)
		if (current_index_buffer != mesh.index_buffer->buffer) {
			current_index_buffer = mesh.index_buffer->buffer;
			vkCmdBindIndexBuffer(cmd, current_index_buffer, zero_offset, VK_INDEX_TYPE_UINT32);
		}

		// Привязываем дескрипторы для модели (с динамическим offset)
		uint32_t offset = i * model_uniorms_alignment;
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
		                       0, 1, &descriptor_set, 1, &offset);

		// Рисуем модель по индексам
		vkCmdDrawIndexed(cmd, mesh.indices, 1, 0, 0, 0);
	}

	// Завершаем рендер-проход
	vkCmdEndRenderPass(cmd);
	vkEndCommandBuffer(cmd);
}

} // namespace

// ============================================================================
// ТОЧКА ВХОДА В ПРОГРАММУ
// ============================================================================

int main() {
	return veekay::run({
		.init = initialize,      // Функция инициализации
		.shutdown = shutdown,    // Функция очистки ресурсов
		.update = update,        // Функция обновления (каждый кадр)
		.render = render,        // Функция рендеринга
	});
}
