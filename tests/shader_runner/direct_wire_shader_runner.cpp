// Test-owned adapter included by shader_runner_dxmt9.cpp to share its parser,
// shader bytecode handling and probe expectations without a second grammar.
// This is cold oracle code: all rendering effects use canonical V2 chunks.
struct ParityVertex {
  float x, y, z, w;
  u32 color;
  float u, v;
};

std::vector<ParityVertex> parityVertices(float l, float t, float r, float b,
                                        bool programmable, bool fan) {
  auto vertex = [=](float x, float y, float u, float v) {
    return ParityVertex{programmable ? x / 32.0f - 1.0f : x,
                        programmable ? 1.0f - y / 32.0f : y,
                        0, 1, 0xff00ff00u, u, v};
  };
  const auto a = vertex(l, t, 0, 0), c = vertex(r, b, 1, 1);
  const auto d = vertex(l, b, 0, 1), e = vertex(r, t, 1, 0);
  if (fan) return {a, e, c, d};
  return {a, e, d, e, c, d};
}

void parityCheck(bool condition, const char* message) {
  if (!condition) fail(message);
}

void runSerialSequence(Device& device, const CorpusTest& test) {
  bool vs = test.vertexShader.has_value();
  std::optional<Rect> activeScissor;
  for (const auto& command : test.sequenceCommands) {
    device.flushCompatibilityReplayDrawBatch();
    std::istringstream in(command);
    std::string op;
    in >> op;
    if (op == "ps" || op == "vs") {
      u32 on;
      in >> on;
      const auto& shader = op == "vs" ? test.vertexShader : test.pixelShader;
      parityCheck(!on || shader.has_value(), "sequence shader missing");
      auto ref = on ? makeShaderRef(*shader) : ShaderRef{};
      if (op == "vs") {
        vs = on;
        device.setVertexShader(ref);
      } else device.setPixelShader(ref);
    } else if (op == "const") {
      std::string stage;
      u32 index;
      std::array<float, 4> value{};
      in >> stage >> index >> value[0] >> value[1] >> value[2] >> value[3];
      std::span<std::array<float, 4>> constants = stage == "vs"
          ? std::span<std::array<float, 4>>(device.mutableVertexShaderFloatConstantsState(index, 1).vsConst.float4)
          : std::span<std::array<float, 4>>(device.mutablePixelShaderFloatConstantsState(index, 1).psConst.float4);
      parityCheck(index < constants.size(), "sequence constant out of range");
      constants[index] = value;
    } else if (op == "clear") {
      ClearDesc clear{};
      clear.clearColor = true;
      in >> clear.color.r >> clear.color.g >> clear.color.b >> clear.color.a;
      auto rt = device.swapChain()->backBuffer();
      clear.colorAttachments[0] = {rt->handle(), rt->level(), rt->multiSampleCount()};
      if (activeScissor) clear.rects.push_back(*activeScissor);
      parityCheck(device.clear(clear) == D3D_OK, "sequence clear failed");
    } else if (op == "scissor") {
      u32 on;
      Rect rect{};
      in >> on >> rect.left >> rect.top >> rect.right >> rect.bottom;
      activeScissor = on ? std::optional(rect) : std::nullopt;
      device.setScissorRect(rect);
      device.setRenderState(RS_SCISSOR_TEST_ENABLE, on);
    } else if (op == "draw") {
      std::string mode;
      float l, t, r, b;
      in >> mode >> l >> t >> r >> b;
      parityCheck(mode == "fan" || mode == "up" || mode == "bound" || mode == "indexed",
                  "unknown sequence draw mode");
      const bool fan = mode == "fan";
      auto vertices = parityVertices(l, t, r, b, vs, fan);
      device.setFVF((vs ? kFvfXyzw : kFvfXyzrhw) | kFvfDiffuse | kFvfTex1);
      if (vs) device.setVertexDeclaration({
          {0, 0, kDeclTypeFloat4, 0, kDeclUsagePosition, 0},
          {0, 16, kDeclTypeD3DColor, 0, kDeclUsageColor, 0},
          {0, 20, 1, 0, 5, 0}});
      auto type = fan ? PrimitiveType::TriangleFan : PrimitiveType::TriangleList;
      if (mode == "bound") {
        auto buffer = device.createBuffer({static_cast<u32>(vertices.size() * sizeof(ParityVertex)),
                                           Pool::Default, UsageVertexBuffer});
        parityCheck(bool(buffer), "sequence buffer creation failed");
        auto lock = buffer->lock(0, vertices.size() * sizeof(ParityVertex), 0);
        parityCheck(lock.data != nullptr, "sequence buffer lock failed");
        std::memcpy(lock.data, vertices.data(), vertices.size() * sizeof(ParityVertex));
        buffer->unlock();
        device.setStreamSource(0, buffer, 0, sizeof(ParityVertex));
        parityCheck(device.drawPrimitive(type, 2) == D3D_OK, "sequence bound draw failed");
      } else if (mode == "indexed") {
        const std::array<u16, 6> indices{0, 1, 2, 3, 4, 5};
        parityCheck(device.drawIndexedPrimitiveUP(type, 2,
            std::span<const u8>(reinterpret_cast<const u8*>(vertices.data()),
                                vertices.size() * sizeof(ParityVertex)),
            std::span<const u8>(reinterpret_cast<const u8*>(indices.data()), sizeof(indices)),
            IndexType::UInt16, sizeof(ParityVertex)) == D3D_OK, "sequence indexed draw failed");
      } else {
        parityCheck(device.drawPrimitiveUP(type, 2,
            std::span<const u8>(reinterpret_cast<const u8*>(vertices.data()),
                                vertices.size() * sizeof(ParityVertex)),
            sizeof(ParityVertex)) == D3D_OK, "sequence UP draw failed");
      }
    } else fail("unknown sequence command");
    parityCheck(!in.fail(), "malformed sequence command");
  }
}

struct ParityWire {
  struct Section { u16 kind, size; u32 count; std::vector<std::byte> bytes; };
  D9CDevice* device;
  std::vector<D9CCommandChunkWireHandleEntry> handles;
  std::vector<Section> sections;
  std::vector<D9CCommandChunkWireRecordHeader> records;
  std::vector<std::byte> arena;
  u32 firstHandle = 0;

  template<class T> u32 handle(T* object, u32 kind) {
    parityCheck(object != nullptr, "missing wire resource");
    const auto index = static_cast<u32>(handles.size());
    handles.push_back({kind, object->wireIdentity.generation, object->wireIdentity.objectId});
    return index;
  }
  template<class T> void section(u16 kind, const T& value) {
    Section section{kind, sizeof(T), 1, {}};
    auto bytes = std::as_bytes(std::span(&value, 1));
    section.bytes.assign(bytes.begin(), bytes.end());
    sections.push_back(std::move(section));
  }
  void rawSection(u16 kind, std::span<const std::byte> bytes) {
    sections.push_back({kind, 1, static_cast<u32>(bytes.size()), {bytes.begin(), bytes.end()}});
  }
  void submit(u16 opcode, std::span<const std::byte> payload) {
    records.push_back({opcode, 0, static_cast<u32>(arena.size()),
        static_cast<u32>(payload.size()), firstHandle,
        static_cast<u32>(handles.size()) - firstHandle, 0, 0});
    firstHandle = handles.size();
    arena.insert(arena.end(), payload.begin(), payload.end());
  }
  void commit() {
    D9CCommandChunkWireHeader header{};
    header.version = 2;
    header.headerSize = sizeof(header);
    header.recordHeaderSize = sizeof(D9CCommandChunkWireRecordHeader);
    header.handleEntrySize = sizeof(D9CCommandChunkWireHandleEntry);
    header.recordTableOffset = sizeof(header);
    header.recordCount = records.size();
    header.handleTableOffset = sizeof(header) + records.size() * sizeof(records[0]);
    header.handleCount = handles.size();
    header.payloadArenaOffset = header.handleTableOffset + handles.size() * sizeof(handles[0]);
    header.payloadArenaSize = arena.size();
    std::vector<std::byte> bytes(header.payloadArenaOffset + arena.size());
    std::memcpy(bytes.data(), &header, sizeof(header));
    std::memcpy(bytes.data() + header.recordTableOffset, records.data(), records.size() * sizeof(records[0]));
    if (!handles.empty())
      std::memcpy(bytes.data() + header.handleTableOffset, handles.data(), handles.size() * sizeof(handles[0]));
    std::memcpy(bytes.data() + header.payloadArenaOffset, arena.data(), arena.size());
    auto address = reinterpret_cast<std::uintptr_t>(bytes.data());
    D9CCommandChunk chunk{};
    chunk.version = D9C_COMMAND_CHUNK_VERSION;
    chunk.recordCount = records.size();
    chunk.handleCount = handles.size();
    chunk.recordBytes = bytes.size();
    chunk.records = {static_cast<u32>(address), static_cast<u32>(address >> 32)};
    parityCheck(dxmt9c_device_commit_chunk(device, &chunk) == D3D_OK, "parity V2 commit failed");
    records.clear();
    firstHandle = 0;
    arena.clear();
    handles.clear();
  }
  template<class T> void fixed(u16 opcode, const T& value) {
    submit(opcode, std::as_bytes(std::span(&value, 1)));
  }
  void state(u16 opcode = D9C_COMMAND_RECORD_APPLY_STATE,
             D9CCommandChunkWireDrawHeader draw = {}) {
    std::sort(sections.begin(), sections.end(), [](const auto& a, const auto& b) { return a.kind < b.kind; });
    draw.sectionCount = sections.size();
    draw.sectionTableOffset = sizeof(draw);
    draw.sectionPayloadOffset = sizeof(draw) + sections.size() * sizeof(D9CCommandChunkWireSectionDesc);
    std::vector<std::byte> bytes(draw.sectionPayloadOffset);
    std::memcpy(bytes.data(), &draw, sizeof(draw));
    for (size_t i = 0; i < sections.size(); ++i) {
      const auto& section = sections[i];
      D9CCommandChunkWireSectionDesc desc{section.kind, section.size, section.count,
          static_cast<u32>(bytes.size()), static_cast<u32>(section.bytes.size())};
      std::memcpy(bytes.data() + sizeof(draw) + i * sizeof(desc), &desc, sizeof(desc));
      bytes.insert(bytes.end(), section.bytes.begin(), section.bytes.end());
    }
    submit(opcode, bytes);
    sections.clear();
  }
};

void runDirectWire(const CorpusTest& test) {
  // Deliberately narrow registration: never turn an unimplemented legacy draw
  // helper into a passing clear-only test. Extend this adapter with each new
  // representative fixture rather than silently skipping its effects.
  parityCheck(!test.drawDxmt9VsColorTriangle && !test.drawDxmt9VsIndexedColorTriangle &&
      !test.drawDxmt9VsIndexedUpColorTriangle && !test.drawDxmt9VsMultistreamColorTriangle &&
      !test.drawDxmt9FfpThenVsColorTriangle && !test.drawDxmt9VsColorTriangleThenFfp &&
      test.renderTargetSetups.empty() && !test.clearDepth && test.transformSetups.empty() &&
      test.textureTransformSetups.empty() && test.textureUpdates.empty() &&
      test.textureMipGenerations.empty() && test.textureLods.empty(),
      "fixture uses an unsupported direct parity operation");
  const D9CPresentParams params{.backBufferWidth = 64, .backBufferHeight = 64,
      .backBufferFormat = 21, .backBufferCount = 1, .swapEffect = 1,
      .windowed = 1, .presentationInterval = 0x80000000u};
  auto factory = dxmt9c_factory_create();
  parityCheck(factory != nullptr, "parity factory creation failed");
  auto device = dxmt9c_factory_create_device(factory, 0, &params, 0, nullptr);
  parityCheck(device && device->directWireEnabled && device->replayOffload == nullptr,
              "direct-wire lane was not selected (or replay worker exists)");
  auto rt = dxmt9c_device_get_render_target(device, 0);
  auto upper = device->dev().upperDevice();
  ParityWire wire{device, {}, {}, {}, {}, 0};
  wire.section(7, D9CCommandChunkWireRenderTargetBinding{0, 1, wire.handle(rt, 1), 0});
  wire.section(9, D9CViewport{0, 0, 64, 64, 0, 1});
  wire.section(1, D9CCommandChunkWireRenderState{RS_CULL_MODE, static_cast<u32>(CullMode::None)});
  wire.state();
  auto renderState = [&](u32 state, u32 value) {
    wire.section(1, D9CCommandChunkWireRenderState{state, value});
    wire.state();
  };
  if (test.scissor) {
    auto r = *test.scissor;
    wire.section(10, D9CRect{r.left, r.top, r.right, r.bottom});
    wire.state();
  }
  if (test.viewport) {
    auto v = *test.viewport;
    wire.section(9, D9CViewport{v.x, v.y, v.width, v.height, v.minZ, v.maxZ});
    wire.state();
  }
  for (const auto& state : test.renderStateSetups) renderState(state.state, state.value);
  if (test.zEnable) renderState(RS_Z_ENABLE, *test.zEnable);
  if (test.cullMode) renderState(RS_CULL_MODE, *test.cullMode);
  if (test.colorWriteMask) renderState(RS_COLOR_WRITE_ENABLE, *test.colorWriteMask);
  std::vector<D9CShader*> shaders;
  auto shader = [&](const std::optional<ShaderSection>& section) -> D9CShader* {
    if (!section) return nullptr;
    std::vector<u32> words(section->bytecode.size() / 4);
    std::memcpy(words.data(), section->bytecode.data(), section->bytecode.size());
    auto object = section->kind == ShaderSection::Kind::Vertex
        ? dxmt9c_device_create_vertex_shader(device, words.data())
        : dxmt9c_device_create_pixel_shader(device, words.data());
    parityCheck(object != nullptr, "parity shader creation failed");
    shaders.push_back(object);
    return object;
  };
  auto vertexShader = shader(test.vertexShader), pixelShader = shader(test.pixelShader);
  auto bindShader = [&](bool vs, D9CShader* object) {
    // valid=0 leaves a slot unchanged; explicit FFP unbinding is valid + null.
    wire.section(4, D9CCommandChunkWireShaderBinding{vs ? 0u : 1u, 1u,
        object ? wire.handle(object, 3) : D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX, 0});
    wire.state();
  };
  bindShader(true, vertexShader);
  bindShader(false, pixelShader);
  auto constant = [&](bool vs, u32 index, const std::array<float, 4>& values) {
    struct Payload { D9CCommandChunkWireSetConst range; std::array<float, 4> value; };
    wire.fixed(vs ? 14 : 17, Payload{{index, 1}, values});
  };
  for (const auto& value : test.shaderFloatConsts)
    constant(value.kind == ShaderSection::Kind::Vertex, value.index, value.value);
  std::vector<D9CTexture*> textures;
  std::unordered_map<u32, D9CTexture*> textureIds;
  for (const auto& setup : test.textureSetups) {
    parityCheck(setup.type == TextureType::TwoD && setup.format == Format::A8R8G8B8,
                "direct parity texture format not implemented");
    const auto& level = setup.levels.front();
    auto texture = dxmt9c_device_create_texture(device, level.width, level.height,
        setup.levels.size(), 0, 21, 1);
    parityCheck(texture != nullptr, "parity texture creation failed");
    textures.push_back(texture);
    textureIds[setup.id] = texture;
    for (u32 mip = 0; mip < setup.levels.size(); ++mip) {
      const auto& data = setup.levels[mip];
      D9CLockedRect lock{};
      parityCheck(dxmt9c_texture_lock_rect(texture, mip, &lock, nullptr, 0) == D3D_OK,
                  "parity texture lock failed");
      for (u32 y = 0; y < data.height; ++y)
        std::memcpy(static_cast<u8*>(lock.bits) + y * lock.pitch,
                    data.texels.data() + y * data.width, data.width * 4);
      parityCheck(dxmt9c_texture_unlock_rect(texture, mip) == D3D_OK, "parity texture unlock failed");
    }
  }
  for (const auto& binding : test.textureBinds) {
    auto object = textureIds.at(binding.textureId);
    wire.section(2, D9CCommandChunkWireTextureBinding{binding.stage, 1, wire.handle(object, 0), 0});
    wire.state();
  }
  for (const auto& setup : test.samplerSetups) for (auto [state, value] : setup.states) {
    wire.section(14, D9CDrawPacketSamplerState{setup.stage, state, value});
    wire.state();
  }
  for (const auto& setup : test.textureStageSetups) for (auto [state, value] : setup.states) {
    wire.section(13, D9CDrawPacketTextureStageState{setup.stage, state, value});
    wire.state();
  }
  std::optional<D9CRect> activeScissor;
  auto clear = [&](ColorRGBA color) {
    const auto bgra = toBGRA(color);
    const u32 argb = u32(bgra[0]) | (u32(bgra[1]) << 8) | (u32(bgra[2]) << 16) | (u32(bgra[3]) << 24);
    const D9CCommandChunkWireClear header{1, argb, 1, 0, activeScissor ? 1u : 0u,
        sizeof(D9CCommandChunkWireClear)};
    if (activeScissor) {
      // Sequence clears explicitly use the active rectangle; D3D9 Clear itself
      // ignores draw scissor state, so it must travel as a trailing clearRect.
      struct Payload { D9CCommandChunkWireClear clear; D9CRect rect; };
      wire.fixed(20, Payload{header, *activeScissor});
    } else wire.fixed(20, header);
  };
  clear(test.clearColor.value_or(ColorRGBA{0, 0, 0, 1}));
  bool vs = vertexShader != nullptr;
  const D9CVertexElement elements[] = {
      {0, 0, kDeclTypeFloat4, 0, kDeclUsagePosition, 0},
      {0, 16, kDeclTypeD3DColor, 0, kDeclUsageColor, 0},
      {0, 20, 1, 0, 5, 0},
      {0xff, 0, 17, 0, 0, 0}};
  auto declaration = dxmt9c_device_create_vertex_declaration(device, elements);
  parityCheck(declaration != nullptr, "parity declaration creation failed");
  std::vector<D9CBuffer*> buffers;
  auto draw = [&](std::string_view mode, float l, float t, float r, float b, u32 fvf = 0) {
    parityCheck(mode == "fan" || mode == "up" || mode == "bound" || mode == "indexed",
                "unknown direct draw mode");
    auto vertices = parityVertices(l, t, r, b, vs, mode == "fan");
    wire.section(5, D9CCommandChunkWireVertexInput{1, vs ? 1u : 0u,
        fvf ? fvf : (vs ? kFvfXyzw : kFvfXyzrhw) | kFvfDiffuse | kFvfTex1,
        vs ? wire.handle(declaration, 4) : D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX});
    D9CCommandChunkWireDrawHeader header{};
    header.primitiveType = mode == "fan" ? 6 : 4;
    header.primitiveCount = 2;
    u16 opcode = 3;
    if (mode == "bound") {
      auto buffer = dxmt9c_device_create_vertex_buffer(device, vertices.size() * sizeof(ParityVertex), 0, 0, 0);
      parityCheck(buffer != nullptr, "parity vertex buffer creation failed");
      buffers.push_back(buffer);
      void* mapped = nullptr;
      parityCheck(dxmt9c_buffer_lock(buffer, 0, 0, &mapped, 0) == D3D_OK, "parity buffer lock failed");
      std::memcpy(mapped, vertices.data(), vertices.size() * sizeof(ParityVertex));
      parityCheck(dxmt9c_buffer_unlock(buffer) == D3D_OK, "parity buffer unlock failed");
      wire.section(3, D9CCommandChunkWireStreamBinding{0, 1, wire.handle(buffer, 2), 0, sizeof(ParityVertex), 1, 0});
      opcode = 1;
    } else {
      header.stride = sizeof(ParityVertex);
      wire.rawSection(25, std::as_bytes(std::span(vertices)));
      if (mode == "indexed") {
        const std::array<u16, 6> indices{0, 1, 2, 3, 4, 5};
        header.numVertices = 6;
        header.indexFormat = 101;
        wire.rawSection(24, std::as_bytes(std::span(indices)));
        opcode = 4;
      }
    }
    wire.state(opcode, header);
  };
  if (test.drawQuad || test.drawDxmt9SolidQuad) draw("up", 0, 0, 64, 64);
  if (test.drawDxmt9TexturedQuad) draw("up", 0, 0, 64, 64);
  for (const auto& rect : test.solidRectDraws) draw("up", rect.left, rect.top, rect.right, rect.bottom);
  for (const auto& command : test.sequenceCommands) {
    std::istringstream in(command);
    std::string op;
    in >> op;
    if (op == "ps" || op == "vs") {
      u32 on;
      in >> on;
      if (op == "vs") vs = on;
      auto object = op == "vs" ? vertexShader : pixelShader;
      parityCheck(!on || object, "sequence shader missing");
      bindShader(op == "vs", on ? object : nullptr);
    } else if (op == "const") {
      std::string stage;
      u32 index;
      std::array<float, 4> value{};
      in >> stage >> index >> value[0] >> value[1] >> value[2] >> value[3];
      constant(stage == "vs", index, value);
    } else if (op == "clear") {
      ColorRGBA color{};
      in >> color.r >> color.g >> color.b >> color.a;
      clear(color);
    } else if (op == "scissor") {
      u32 on;
      D9CRect rect{};
      in >> on >> rect.left >> rect.top >> rect.right >> rect.bottom;
      activeScissor = on ? std::optional(rect) : std::nullopt;
      wire.section(10, rect);
      wire.state();
      renderState(RS_SCISSOR_TEST_ENABLE, on);
    } else if (op == "draw") {
      std::string mode;
      float l, t, r, b;
      in >> mode >> l >> t >> r >> b;
      draw(mode, l, t, r, b);
    } else fail("unknown direct sequence command");
    parityCheck(!in.fail(), "malformed direct sequence command");
  }
  wire.commit();
  parityCheck(dxmt9::d3d9::drainDeferredReplay(device, "shader-parity"), "direct lane drain failed");
  const auto progress = upper->directEncodeQueue()->progress();
  // encodedOrdinal is the existing cold progress counter (not encodedItems).
  parityCheck(device->directWireEnabled && !device->replayOffload &&
              progress.encodedOrdinal > 0 && !progress.failStop &&
              progress.encodedOrdinal == progress.lastAdmittedOrdinal &&
              progress.completedSeqId == progress.lastAdmittedSeqId && progress.completedSeqId > 0,
              "direct lane coverage assertion failed");
  dxmt9::core::ReadbackDesc readback{};
  readback.source = rt->obj->handle();
  dxmt9::core::ReadbackPixels pixels;
  parityCheck(upper->readbackSurface(readback, pixels), "direct parity readback failed");
  for (const auto& probe : test.probes) {
    parityCheck(probe.target == 0 && probe.x < 64 && probe.y < 64, "invalid direct probe");
    const size_t offset = probe.y * pixels.pitch + probe.x * 4;
    parityCheck(offset + 4 <= pixels.bytes.size(), "short direct readback");
    std::array<u8, 4> actual{};
    std::memcpy(actual.data(), pixels.bytes.data() + offset, 4);
    if (probe.acceptAnyNonClear) {
      parityCheck(actual != toBGRA(test.clearColor.value_or(ColorRGBA{0, 0, 0, 1})), "direct probe-completed failed");
    } else for (size_t i = 0; i < 4; ++i) {
      if (static_cast<u32>(std::abs(int(actual[i]) - int(probe.expected[i]))) > probe.tolerance) {
        std::ostringstream message;
        message << test.path << ": direct probe (" << probe.x << ", " << probe.y
                << ") channel " << i << " expected " << unsigned(probe.expected[i])
                << " got " << unsigned(actual[i]);
        fail(message.str());
      }
    }
  }
  std::cout << "direct-wire coverage: enabled=1 replayOffload=null encodedOrdinal="
            << progress.encodedOrdinal << " probes=" << test.probes.size() << '\n';
  for (auto buffer : buffers) dxmt9c_buffer_release(buffer);
  for (auto texture : textures) dxmt9c_texture_release(texture);
  for (auto object : shaders) dxmt9c_shader_release(object);
  dxmt9c_vdecl_release(declaration);
  dxmt9c_surface_release(rt);
  dxmt9c_device_release(device);
  dxmt9c_factory_release(factory);
}
