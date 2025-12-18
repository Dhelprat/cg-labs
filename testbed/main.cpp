#include <cstdint>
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

constexpr uint32_t max_models = 1024;

struct Vertex {
	veekay::vec3 position;
	veekay::vec3 normal;
	veekay::vec2 uv;
};

struct SceneUniforms {
	veekay::mat4 view_projection;
};

struct ModelUniforms {
	veekay::mat4 model;
	veekay::vec3 albedo_color; float _pad0;
};

struct Mesh {
	veekay::graphics::Buffer* vertex_buffer;
	veekay::graphics::Buffer* index_buffer;
	uint32_t indices;
};

struct Transform {
	veekay::vec3 position = {};
	veekay::vec3 scale = {1.0f, 1.0f, 1.0f};
	veekay::vec3 rotation = {}; // углы в радианах

	// Матрица модели (перемещение, вращение и масштабирование)
	veekay::mat4 matrix() const;
};

struct Model {
	Mesh mesh;
	Transform transform;
	veekay::vec3 albedo_color;
};

struct Camera {
	constexpr static float default_fov = 60.0f;
	constexpr static float default_near_plane = 0.01f;
	constexpr static float default_far_plane = 100.0f;

	veekay::vec3 position = {};
	veekay::vec3 rotation = {}; // углы в радианах

	float fov = default_fov;
	float near_plane = default_near_plane;
	float far_plane = default_far_plane;

	// Матрица вида камеры (обратная трансформация)
	veekay::mat4 view() const;

	// Комбинированная матрица вида и проекции
	veekay::mat4 view_projection(float aspect_ratio) const;
};

// Объекты сцены
inline namespace {
	Camera camera{
		.position = {0.0f, 0.0f, -3.0f} // Камера смотрит на куб
	};

	std::vector<Model> models;
	
	// Переменные анимации
	float rotation_speed = 45.0f; // градусы в секунду
	double last_time = 0.0; // для вычисления delta_time
}

// Объекты Vulkan
inline namespace {
	VkShaderModule vertex_shader_module;
	VkShaderModule fragment_shader_module;

	VkDescriptorPool descriptor_pool;
	VkDescriptorSetLayout descriptor_set_layout;
	VkDescriptorSet descriptor_set;

	VkPipelineLayout pipeline_layout;
	VkPipeline pipeline;

	veekay::graphics::Buffer* scene_uniforms_buffer;
	veekay::graphics::Buffer* model_uniforms_buffer;

	Mesh cube_mesh;

	veekay::graphics::Texture* missing_texture;
	VkSampler missing_texture_sampler;
}

// Вспомогательная функция: градусы  в радианы
float toRadians(float degrees) {
	return degrees * float(M_PI) / 180.0f;
}

// Вспомогательная функция: радианы в градусы
float toDegrees(float radians) {
	return radians * 180.0f / float(M_PI);
}

// Построение матрицы модели из компонентов трансформации
veekay::mat4 Transform::matrix() const {
	// Матрица масштабирования
	auto s = veekay::mat4::scaling(scale);
	
	// Матрицы вращения вокруг осей X, Y, Z
	// mat4::rotation принимает (ось, угол_в_радианах)
	auto rx = veekay::mat4::rotation({1.0f, 0.0f, 0.0f}, rotation.x);
	auto ry = veekay::mat4::rotation({0.0f, 1.0f, 0.0f}, rotation.y);
	auto rz = veekay::mat4::rotation({0.0f, 0.0f, 1.0f}, rotation.z);
	
	// Матрица перемещения
	auto t = veekay::mat4::translation(position);
	
	// Комбинируем трансформации: T * Rz * Ry * Rx * S
	// (применяется справа налево: сначала масштаб, потом повороты, потом перемещение)
	return t * rz * ry * rx * s;
}

// Построение матрицы вида из позиции и поворота камеры
veekay::mat4 Camera::view() const {
	// Для view-матрицы применяем обратные трансформации
	// Сначала обратный поворот, потом обратное перемещение
	
	auto rx = veekay::mat4::rotation({1.0f, 0.0f, 0.0f}, -rotation.x);
	auto ry = veekay::mat4::rotation({0.0f, 1.0f, 0.0f}, -rotation.y);
	auto rz = veekay::mat4::rotation({0.0f, 0.0f, 1.0f}, -rotation.z);
	
	auto t = veekay::mat4::translation(-position);
	
	// Rx * Ry * Rz * T
	return rx * ry * rz * t;
}

// Комбинированная матрица вида-проекции
veekay::mat4 Camera::view_projection(float aspect_ratio) const {
	// Перспективная проекция
	auto projection = veekay::mat4::projection(fov, aspect_ratio, near_plane, far_plane);

	return view() * projection;
}

// Загрузка шейдерного модуля из скомпилированного SPIR-V файла
VkShaderModule loadShaderModule(const char* path) {
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	size_t size = file.tellg();
	std::vector<uint32_t> buffer(size / sizeof(uint32_t));
	file.seekg(0);
	file.read(reinterpret_cast<char*>(buffer.data()), size);
	file.close();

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

// Инициализация: создание графического пайплайна, буферов, мешей
void initialize(VkCommandBuffer cmd) {
	VkDevice& device = veekay::app.vk_device;
	VkPhysicalDevice& physical_device = veekay::app.vk_physical_device;

	{ // Построение графического пайплайна
		// Загрузка вершинного шейдера
		vertex_shader_module = loadShaderModule("./shaders/shader.vert.spv");
		if (!vertex_shader_module) {
			std::cerr << "Failed to load Vulkan vertex shader from file\n";
			veekay::app.running = false;
			return;
		}

		// Загрузка фрагментного шейдера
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
			.pName = "main",
		};

		// Стадия фрагментного шейдера
		stage_infos[1] = VkPipelineShaderStageCreateInfo{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			.stage = VK_SHADER_STAGE_FRAGMENT_BIT,
			.module = fragment_shader_module,
			.pName = "main",
		};

		// Описание формата вершины (сколько байт занимает одна вершина)
		VkVertexInputBindingDescription buffer_binding{
			.binding = 0,
			.stride = sizeof(Vertex),
			.inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
		};

		// Описание атрибутов вершины (position, normal, uv)
		VkVertexInputAttributeDescription attributes[] = {
			{
				.location = 0, // position
				.binding = 0,
				.format = VK_FORMAT_R32G32B32_SFLOAT, // vec3
				.offset = offsetof(Vertex, position),
			},
			{
				.location = 1, // normal
				.binding = 0,
				.format = VK_FORMAT_R32G32B32_SFLOAT, // vec3
				.offset = offsetof(Vertex, normal),
			},
			{
				.location = 2, // uv
				.binding = 0,
				.format = VK_FORMAT_R32G32_SFLOAT, // vec2
				.offset = offsetof(Vertex, uv),
			},
		};

		VkPipelineVertexInputStateCreateInfo input_state_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
			.vertexBindingDescriptionCount = 1,
			.pVertexBindingDescriptions = &buffer_binding,
			.vertexAttributeDescriptionCount = sizeof(attributes) / sizeof(attributes[0]),
			.pVertexAttributeDescriptions = attributes,
		};

		// Топология примитивов: список треугольников
		VkPipelineInputAssemblyStateCreateInfo assembly_state_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
			.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
		};

		// Настройки растеризации
		VkPipelineRasterizationStateCreateInfo raster_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
			.polygonMode = VK_POLYGON_MODE_FILL, // Заливка треугольников
			.cullMode = VK_CULL_MODE_BACK_BIT,   // Отсечение задних граней
			.frontFace = VK_FRONT_FACE_CLOCKWISE, // По часовой стрелке = передняя грань
			.lineWidth = 1.0f,
		};

		// Мультисэмплинг отключен
		VkPipelineMultisampleStateCreateInfo sample_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
			.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
			.sampleShadingEnable = false,
			.minSampleShading = 1.0f,
		};

		// Viewport на всё окно
		VkViewport viewport{
			.x = 0.0f,
			.y = 0.0f,
			.width = static_cast<float>(veekay::app.window_width),
			.height = static_cast<float>(veekay::app.window_height),
			.minDepth = 0.0f,
			.maxDepth = 1.0f,
		};

		VkRect2D scissor{
			.offset = {0, 0},
			.extent = {veekay::app.window_width, veekay::app.window_height},
		};

		VkPipelineViewportStateCreateInfo viewport_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
			.viewportCount = 1,
			.pViewports = &viewport,
			.scissorCount = 1,
			.pScissors = &scissor,
		};

		// Включение depth-тестирования
		VkPipelineDepthStencilStateCreateInfo depth_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
			.depthTestEnable = true,
			.depthWriteEnable = true,
			.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL,
		};

		// Настройка цветового блендинга (без блендинга, просто перезапись)
		VkPipelineColorBlendAttachmentState attachment_info{
			.colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
			                  VK_COLOR_COMPONENT_G_BIT |
			                  VK_COLOR_COMPONENT_B_BIT |
			                  VK_COLOR_COMPONENT_A_BIT,
		};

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

		// Создание layout для descriptor set
		// binding 0: SceneUniforms (view_projection)
		// binding 1: ModelUniforms (model matrix, color) - динамический
		{
			VkDescriptorSetLayoutBinding bindings[] = {
				{
					.binding = 0,
					.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
				},
				{
					.binding = 1,
					.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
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

		// Выделение descriptor set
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

		// Создание pipeline layout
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
		
		// Создание графического пайплайна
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

	// Создание uniform буферов
	scene_uniforms_buffer = new veekay::graphics::Buffer(
		sizeof(SceneUniforms),
		nullptr,
		VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);

	model_uniforms_buffer = new veekay::graphics::Buffer(
		max_models * veekay::graphics::Buffer::structureAlignment(sizeof(ModelUniforms)),
		nullptr,
		VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);

	// Создание заглушки для текстуры (не используется, но требуется для совместимости)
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

		uint32_t pixels[] = {
			0xff000000, 0xffff00ff,
			0xffff00ff, 0xff000000,
		};

		missing_texture = new veekay::graphics::Texture(cmd, 2, 2,
		                                                VK_FORMAT_B8G8R8A8_UNORM,
		                                                pixels);
	}

	// Связывание буферов с descriptor set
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
		};

		vkUpdateDescriptorSets(device, sizeof(write_infos) / sizeof(write_infos[0]),
		                       write_infos, 0, nullptr);
	}

	// Создание меша куба
	// Куб имеет 8 вершин, но для корректного освещения и текстурирования
	// нужно дублировать вершины для каждой грани (24 вершины)
	// 36 индексов = 12 треугольников = 6 граней * 2 треугольника
	{
		std::vector<Vertex> vertices = {
			// Задняя грань (Z-)
			{{-0.5f, -0.5f, -0.5f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f}},
			{{+0.5f, -0.5f, -0.5f}, {0.0f, 0.0f, -1.0f}, {1.0f, 0.0f}},
			{{+0.5f, +0.5f, -0.5f}, {0.0f, 0.0f, -1.0f}, {1.0f, 1.0f}},
			{{-0.5f, +0.5f, -0.5f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f}},

			// Правая грань (X+)
			{{+0.5f, -0.5f, -0.5f}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}},
			{{+0.5f, -0.5f, +0.5f}, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}},
			{{+0.5f, +0.5f, +0.5f}, {1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}},
			{{+0.5f, +0.5f, -0.5f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}},

			// Передняя грань (Z+)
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

		// 36 индексов для 12 треугольников (6 граней по 2 треугольника)
		std::vector<uint32_t> indices = {
			0, 1, 2, 2, 3, 0,       // Задняя грань
			4, 5, 6, 6, 7, 4,       // Правая грань
			8, 9, 10, 10, 11, 8,    // Передняя грань
			12, 13, 14, 14, 15, 12, // Левая грань
			16, 17, 18, 18, 19, 16, // Нижняя грань
			20, 21, 22, 22, 23, 20, // Верхняя грань
		};

		// Создание вершинного буфера на GPU
		cube_mesh.vertex_buffer = new veekay::graphics::Buffer(
			vertices.size() * sizeof(Vertex), vertices.data(),
			VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);

		// Создание индексного буфера на GPU
		cube_mesh.index_buffer = new veekay::graphics::Buffer(
			indices.size() * sizeof(uint32_t), indices.data(),
			VK_BUFFER_USAGE_INDEX_BUFFER_BIT);

		cube_mesh.indices = uint32_t(indices.size());
	}

	// Добавление вращающегося куба в сцену
	models.emplace_back(Model{
		.mesh = cube_mesh,
		.transform = Transform{
			.position = {0.0f, 0.0f, 0.0f}, // Куб в центре
		},
		.albedo_color = veekay::vec3{1.0f, 0.0f, 1.0f} // Оранжевый цвет
	});
}

// Очистка ресурсов
void shutdown() {
	VkDevice& device = veekay::app.vk_device;

	vkDestroySampler(device, missing_texture_sampler, nullptr);
	delete missing_texture;

	delete cube_mesh.index_buffer;
	delete cube_mesh.vertex_buffer;

	delete model_uniforms_buffer;
	delete scene_uniforms_buffer;

	vkDestroyDescriptorSetLayout(device, descriptor_set_layout, nullptr);
	vkDestroyDescriptorPool(device, descriptor_pool, nullptr);

	vkDestroyPipeline(device, pipeline, nullptr);
	vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
	vkDestroyShaderModule(device, fragment_shader_module, nullptr);
	vkDestroyShaderModule(device, vertex_shader_module, nullptr);
}

// Обновление состояния сцены каждый кадр
void update(double time) {
	// Вычисление delta_time
	double delta_time = time - last_time;
	last_time = time;

	// UI для управления скоростью вращения куба
	ImGui::Begin("Rotating Cube Controls");
	ImGui::Text("Lab 1 - Variant 1: Rotating Cube");
	ImGui::Separator();
	
	// Слайдер для изменения скорости вращения
	ImGui::SliderFloat("Speed", &rotation_speed, -180.0f, 180.0f);
	
	// Кнопка сброса скорости
	if (ImGui::Button("Reset Speed")) {
		rotation_speed = 0.0f;
	}
	
	ImGui::Separator();
	
	// Отображение текущего угла поворота
	if (models.size() > 0) {
		float current_angle_degrees = toDegrees(models[0].transform.rotation.y);
		// Нормализуем угол в диапазон [0, 360)
		while (current_angle_degrees < 0.0f) current_angle_degrees += 360.0f;
		while (current_angle_degrees >= 360.0f) current_angle_degrees -= 360.0f;
		
		ImGui::Text("Current Y rotation: %.1f degrees", current_angle_degrees);
	}
	
	ImGui::End();

	// Управление камерой (только когда курсор не над UI)
	if (!ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered()) {
		using namespace veekay::input;

		// Вращение камеры при зажатой левой кнопке мыши
		if (mouse::isButtonDown(mouse::Button::left)) {
			auto move_delta = mouse::cursorDelta();
			
			// Обновление поворота камеры на основе движения мыши
			camera.rotation.y += toRadians(move_delta.x * 0.1f);
			camera.rotation.x += toRadians(move_delta.y * 0.1f);
			
			// Ограничение наклона камеры, чтобы избежать переворота
			const float max_pitch = toRadians(89.0f);
			if (camera.rotation.x > max_pitch) camera.rotation.x = max_pitch;
			if (camera.rotation.x < -max_pitch) camera.rotation.x = -max_pitch;
		}

		// Вычисление векторов направления камеры
		float pitch = camera.rotation.x;
		float yaw = camera.rotation.y;
		
		veekay::vec3 front = {
			cos(pitch) * sin(yaw),
			sin(pitch),
			cos(pitch) * cos(yaw)
		};
		
		veekay::vec3 world_up = {0.0f, 1.0f, 0.0f};
		veekay::vec3 right = veekay::vec3::normalized(veekay::vec3::cross(front, world_up));
		veekay::vec3 up = veekay::vec3::cross(right, front);

		// Перемещение камеры клавишами WASD/QZ
		float speed = 2.0f * delta_time;
		
		if (keyboard::isKeyDown(keyboard::Key::w))
			camera.position += front * speed;
		if (keyboard::isKeyDown(keyboard::Key::s))
			camera.position -= front * speed;
		if (keyboard::isKeyDown(keyboard::Key::d))
			camera.position += right * speed;
		if (keyboard::isKeyDown(keyboard::Key::a))
			camera.position -= right * speed;
		if (keyboard::isKeyDown(keyboard::Key::q))
			camera.position += up * speed;
		if (keyboard::isKeyDown(keyboard::Key::z))
			camera.position -= up * speed;
	}

	// Обновление вращения куба вокруг оси Y
	if (models.size() > 0) {
		// Увеличиваем угол вращения пропорционально времени и скорости
		models[0].transform.rotation.y += toRadians(rotation_speed * delta_time);
		
		// Нормализация угла
		const float two_pi = 2.0f * M_PI;
		if (models[0].transform.rotation.y >= two_pi) {
			models[0].transform.rotation.y -= two_pi;
		} else if (models[0].transform.rotation.y < 0.0f) {
			models[0].transform.rotation.y += two_pi;
		}
	}

	// Обновление uniform-буферов
	float aspect_ratio = float(veekay::app.window_width) / float(veekay::app.window_height);
	
	// SceneUniforms: матрица вида-проекции
	SceneUniforms scene_uniforms{
		.view_projection = camera.view_projection(aspect_ratio),
	};

	// ModelUniforms: матрица модели и цвет для каждого объекта
	std::vector<ModelUniforms> model_uniforms(models.size());
	for (size_t i = 0, n = models.size(); i < n; ++i) {
		const Model& model = models[i];
		ModelUniforms& uniforms = model_uniforms[i];

		uniforms.model = model.transform.matrix();
		uniforms.albedo_color = model.albedo_color;
	}

	// Копирование в GPU буферы
	*(SceneUniforms*)scene_uniforms_buffer->mapped_region = scene_uniforms;

	const size_t alignment = veekay::graphics::Buffer::structureAlignment(sizeof(ModelUniforms));

	for (size_t i = 0, n = model_uniforms.size(); i < n; ++i) {
		const ModelUniforms& uniforms = model_uniforms[i];
		char* const pointer = static_cast<char*>(model_uniforms_buffer->mapped_region) + i * alignment;
		*reinterpret_cast<ModelUniforms*>(pointer) = uniforms;
	}
}

// Запись команд рендеринга
void render(VkCommandBuffer cmd, VkFramebuffer framebuffer) {
	vkResetCommandBuffer(cmd, 0);

	// Начало записи команд
	{
		VkCommandBufferBeginInfo info{
			.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
			.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
		};

		vkBeginCommandBuffer(cmd, &info);
	}

	// Начало render pass с очисткой цвета и глубины
	{
		VkClearValue clear_color{.color = {{0.1f, 0.1f, 0.15f, 1.0f}}}; // Темно-синий фон
		VkClearValue clear_depth{.depthStencil = {1.0f, 0}};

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

	// Привязка графического пайплайна
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	VkDeviceSize zero_offset = 0;

	VkBuffer current_vertex_buffer = VK_NULL_HANDLE;
	VkBuffer current_index_buffer = VK_NULL_HANDLE;

	const size_t model_uniforms_alignment =
		veekay::graphics::Buffer::structureAlignment(sizeof(ModelUniforms));

	// Отрисовка всех моделей
	for (size_t i = 0, n = models.size(); i < n; ++i) {
		const Model& model = models[i];
		const Mesh& mesh = model.mesh;

		// Привязка вершинного буфера (если изменился)
		if (current_vertex_buffer != mesh.vertex_buffer->buffer) {
			current_vertex_buffer = mesh.vertex_buffer->buffer;
			vkCmdBindVertexBuffers(cmd, 0, 1, &current_vertex_buffer, &zero_offset);
		}

		// Привязка индексного буфера (если изменился)
		if (current_index_buffer != mesh.index_buffer->buffer) {
			current_index_buffer = mesh.index_buffer->buffer;
			vkCmdBindIndexBuffer(cmd, current_index_buffer, zero_offset, VK_INDEX_TYPE_UINT32);
		}

		// Привязка descriptor set с динамическим смещением для ModelUniforms
		uint32_t offset = i * model_uniforms_alignment;
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
		                        0, 1, &descriptor_set, 1, &offset);

		// Команда отрисовки индексированных треугольников
		vkCmdDrawIndexed(cmd, mesh.indices, 1, 0, 0, 0);
	}

	vkCmdEndRenderPass(cmd);
	vkEndCommandBuffer(cmd);
}

} // namespace

int main() {
	return veekay::run({
		.init = initialize,
		.shutdown = shutdown,
		.update = update,
		.render = render,
	});
}
