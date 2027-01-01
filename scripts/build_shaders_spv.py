#!/usr/bin/env python3
"""
Deterministic SPIR-V 1.0 generator for Chrome64 Vulkan shaders (RE-007).
Produces src/renderer/vulkan_shaders_spv.h matching shaders/*.vert and shaders/*.frag
without requiring external glslc/Vulkan SDK installation.
"""

import math
import pathlib
import struct

SPIRV_MAGIC = 0x07230203
SPIRV_VERSION_1_0 = 0x00010000

# Opcodes
OP_EXT_INST_IMPORT = 11
OP_EXT_INST = 12
OP_MEMORY_MODEL = 14
OP_ENTRY_POINT = 15
OP_EXECUTION_MODE = 16
OP_CAPABILITY = 17
OP_TYPE_VOID = 19
OP_TYPE_BOOL = 20
OP_TYPE_INT = 21
OP_TYPE_FLOAT = 22
OP_TYPE_VECTOR = 23
OP_TYPE_MATRIX = 24
OP_TYPE_IMAGE = 25
OP_TYPE_SAMPLED_IMAGE = 27
OP_TYPE_ARRAY = 28
OP_TYPE_STRUCT = 30
OP_TYPE_POINTER = 32
OP_TYPE_FUNCTION = 33
OP_CONSTANT = 43
OP_CONSTANT_COMPOSITE = 44
OP_FUNCTION = 54
OP_FUNCTION_END = 56
OP_VARIABLE = 59
OP_LOAD = 61
OP_STORE = 62
OP_ACCESS_CHAIN = 65
OP_DECORATE = 71
OP_MEMBER_DECORATE = 72
OP_VECTOR_SHUFFLE = 79
OP_COMPOSITE_CONSTRUCT = 80
OP_COMPOSITE_EXTRACT = 81
OP_IMAGE_SAMPLE_IMPLICIT_LOD = 87
OP_IMAGE_SAMPLE_EXPLICIT_LOD = 88
OP_CONVERT_F_TO_S = 110
OP_CONVERT_S_TO_F = 111
OP_FNEGATE = 127
OP_IADD = 128
OP_FADD = 129
OP_ISUB = 130
OP_FSUB = 131
OP_IMUL = 132
OP_FMUL = 133
OP_FDIV = 136
OP_VECTOR_TIMES_SCALAR = 142
OP_MATRIX_TIMES_VECTOR = 145
OP_DOT = 148
OP_LOGICAL_EQUAL = 164
OP_LOGICAL_OR = 166
OP_LOGICAL_AND = 167
OP_LOGICAL_NOT = 168
OP_SELECT = 169
OP_INOT_EQUAL = 171
OP_SLESS_THAN = 177
OP_FORD_LESS_THAN = 184
OP_FORD_GREATER_THAN = 186
OP_FORD_LESS_THAN_EQUAL = 188
OP_FORD_GREATER_THAN_EQUAL = 190
OP_SHIFT_RIGHT_LOGICAL = 194
OP_SHIFT_LEFT_LOGICAL = 196
OP_BITWISE_AND = 199
OP_PHI = 245
OP_LOOP_MERGE = 246
OP_SELECTION_MERGE = 247
OP_LABEL = 248
OP_BRANCH = 249
OP_BRANCH_CONDITIONAL = 250
OP_KILL = 252
OP_RETURN = 253

# Storage Classes
SC_UNIFORM_CONSTANT = 0
SC_INPUT = 1
SC_UNIFORM = 2
SC_OUTPUT = 3
SC_PUSH_CONSTANT = 9

# Decorations
DEC_BLOCK = 2
DEC_COL_MAJOR = 5
DEC_ARRAY_STRIDE = 6
DEC_MATRIX_STRIDE = 7
DEC_BUILTIN = 11
DEC_LOCATION = 30
DEC_BINDING = 33
DEC_DESCRIPTOR_SET = 34
DEC_OFFSET = 35

BUILTIN_POSITION = 0
BUILTIN_FRAG_COORD = 15
BUILTIN_FRONT_FACING = 17
BUILTIN_VERTEX_INDEX = 42

# GLSL.std.450 extended instructions
GLSL_FABS = 4
GLSL_FLOOR = 8
GLSL_FRACT = 10
GLSL_SIN = 13
GLSL_COS = 14
GLSL_POW = 26
GLSL_EXP = 27
GLSL_SQRT = 31
GLSL_FMIN = 37
GLSL_FMAX = 40
GLSL_FCLAMP = 43
GLSL_FMIX = 46
GLSL_SMOOTHSTEP = 49
GLSL_LENGTH = 66
GLSL_NORMALIZE = 69


def encode_string(s: str) -> list[int]:
    b = s.encode("utf-8") + b"\x00"
    while len(b) % 4 != 0:
        b += b"\x00"
    return list(struct.unpack(f"<{len(b) // 4}I", b))


def f32_word(val: float) -> int:
    return struct.unpack("<I", struct.pack("<f", val))[0]


def i32_word(val: int) -> int:
    return struct.unpack("<I", struct.pack("<i", val))[0]


class SpvBuilder:
    def __init__(self, exec_model: int):
        self.next_id = 1
        self.exec_model = exec_model  # 0 = Vertex, 4 = Fragment
        self.glsl_id = self.alloc()
        self.main_id = self.alloc()
        self.interface_ids: list[int] = []
        self.decorations: list[list[int]] = []
        self.types_consts_vars: list[list[int]] = []
        self.body: list[list[int]] = []

        # Common core types
        self.t_void = self.type_void()
        self.t_bool = self.type_bool()
        self.t_bvec3 = self.type_vector(self.t_bool, 3)
        self.t_i32 = self.type_int(32, 1)
        self.t_f32 = self.type_float(32)
        self.t_vec2 = self.type_vector(self.t_f32, 2)
        self.t_vec3 = self.type_vector(self.t_f32, 3)
        self.t_vec4 = self.type_vector(self.t_f32, 4)
        self.t_mat4 = self.type_matrix(self.t_vec4, 4)
        self.t_fn_void = self.type_function(self.t_void)

        self.c_i0 = self.const_i32(0)
        self.c_i1 = self.const_i32(1)
        self.c_i2 = self.const_i32(2)
        self.c_i3 = self.const_i32(3)
        self.c_i4 = self.const_i32(4)
        self.c_i5 = self.const_i32(5)
        self.c_i6 = self.const_i32(6)
        self.c_i7 = self.const_i32(7)
        self.c_i8 = self.const_i32(8)
        self.c_i9 = self.const_i32(9)
        self.c_i10 = self.const_i32(10)
        self.c_i11 = self.const_i32(11)
        self.c_i12 = self.const_i32(12)
        self.c_i13 = self.const_i32(13)
        self.c_i14 = self.const_i32(14)
        self.c_i15 = self.const_i32(15)
        self.c_i16 = self.const_i32(16)
        self.c_i17 = self.const_i32(17)
        self.c_i28_len = self.const_i32(28)
        self.c_i32_len = self.const_i32(32)

    def alloc(self) -> int:
        i = self.next_id
        self.next_id += 1
        return i

    @staticmethod
    def inst(op: int, *words: int) -> list[int]:
        return [((len(words) + 1) << 16) | op, *words]

    def type_void(self) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_TYPE_VOID, r))
        return r

    def type_bool(self) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_TYPE_BOOL, r))
        return r

    def type_int(self, width: int, signed: int) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_TYPE_INT, r, width, signed))
        return r

    def type_float(self, width: int) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_TYPE_FLOAT, r, width))
        return r

    def type_vector(self, comp: int, count: int) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_TYPE_VECTOR, r, comp, count))
        return r

    def type_matrix(self, col: int, count: int) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_TYPE_MATRIX, r, col, count))
        return r

    def type_image_2d(self) -> int:
        r = self.alloc()
        # SampledType=f32, Dim=2D(1), Depth=0, Arrayed=0, MS=0, Sampled=1, Format=Unknown(0)
        self.types_consts_vars.append(self.inst(OP_TYPE_IMAGE, r, self.t_f32, 1, 0, 0, 0, 1, 0))
        return r

    def type_sampled_image(self, img_t: int) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_TYPE_SAMPLED_IMAGE, r, img_t))
        return r

    def type_struct(self, members: list[int]) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_TYPE_STRUCT, r, *members))
        return r

    def type_array(self, elem_t: int, length_const_id: int, stride: int) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_TYPE_ARRAY, r, elem_t, length_const_id))
        self.decorate(r, DEC_ARRAY_STRIDE, stride)
        return r

    def type_ptr(self, sc: int, inner: int) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_TYPE_POINTER, r, sc, inner))
        return r

    def type_function(self, ret: int) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_TYPE_FUNCTION, r, ret))
        return r

    def const_i32(self, v: int) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_CONSTANT, self.t_i32, r, i32_word(v)))
        return r

    def const_f32(self, v: float) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_CONSTANT, self.t_f32, r, f32_word(v)))
        return r

    def const_composite(self, t: int, elems: list[int]) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_CONSTANT_COMPOSITE, t, r, *elems))
        return r

    def decorate(self, target: int, dec: int, *args: int):
        self.decorations.append(self.inst(OP_DECORATE, target, dec, *args))

    def member_decorate(self, target: int, member: int, dec: int, *args: int):
        self.decorations.append(self.inst(OP_MEMBER_DECORATE, target, member, dec, *args))

    def global_var(self, ptr_type: int, sc: int, add_to_interface: bool = False) -> int:
        r = self.alloc()
        self.types_consts_vars.append(self.inst(OP_VARIABLE, ptr_type, r, sc))
        if add_to_interface:
            self.interface_ids.append(r)
        return r

    def emit(self, op: int, *words: int):
        self.body.append(self.inst(op, *words))

    def emit_res(self, op: int, res_type: int, *args: int) -> int:
        r = self.alloc()
        self.body.append(self.inst(op, res_type, r, *args))
        return r

    def add_scene_ubo(self) -> tuple[int, int, int]:
        """Adds set=0, binding=0 SceneUniforms UBO (4240 B) and returns (var_id, ptr_mat4_uniform, ptr_vec4_uniform)."""
        t_vec4_arr32 = self.type_array(self.t_vec4, self.c_i32_len, 16)
        t_vec4_arr4 = self.type_array(self.t_vec4, self.c_i4, 16)
        t_mat4_arr28 = self.type_array(self.t_mat4, self.c_i28_len, 64)
        t_ubo = self.type_struct([
            self.t_mat4, self.t_mat4, self.t_mat4,
            self.t_vec4, self.t_vec4, self.t_vec4,
            self.t_vec4, self.t_vec4,
            self.t_vec4,
            t_vec4_arr32, t_vec4_arr32, t_vec4_arr32,
            t_mat4_arr28, self.t_vec4,
            t_vec4_arr32,
            self.t_vec4, self.t_vec4,
            t_vec4_arr4,
        ])
        self.decorate(t_ubo, DEC_BLOCK)
        for idx, off in [(0, 0), (1, 64), (2, 128)]:
            self.member_decorate(t_ubo, idx, DEC_COL_MAJOR)
            self.member_decorate(t_ubo, idx, DEC_OFFSET, off)
            self.member_decorate(t_ubo, idx, DEC_MATRIX_STRIDE, 16)
        self.member_decorate(t_ubo, 3, DEC_OFFSET, 192)
        self.member_decorate(t_ubo, 4, DEC_OFFSET, 208)
        self.member_decorate(t_ubo, 5, DEC_OFFSET, 224)
        self.member_decorate(t_ubo, 6, DEC_OFFSET, 240)
        self.member_decorate(t_ubo, 7, DEC_OFFSET, 256)
        self.member_decorate(t_ubo, 8, DEC_OFFSET, 272)
        self.member_decorate(t_ubo, 9, DEC_OFFSET, 288)
        self.member_decorate(t_ubo, 10, DEC_OFFSET, 800)
        self.member_decorate(t_ubo, 11, DEC_OFFSET, 1312)
        self.member_decorate(t_ubo, 12, DEC_COL_MAJOR)
        self.member_decorate(t_ubo, 12, DEC_OFFSET, 1824)
        self.member_decorate(t_ubo, 12, DEC_MATRIX_STRIDE, 16)
        self.member_decorate(t_ubo, 13, DEC_OFFSET, 3616)
        self.member_decorate(t_ubo, 14, DEC_OFFSET, 3632)
        self.member_decorate(t_ubo, 15, DEC_OFFSET, 4144)
        self.member_decorate(t_ubo, 16, DEC_OFFSET, 4160)
        self.member_decorate(t_ubo, 17, DEC_OFFSET, 4176)
        ptr_ubo = self.type_ptr(SC_UNIFORM, t_ubo)
        var_ubo = self.global_var(ptr_ubo, SC_UNIFORM)
        self.decorate(var_ubo, DEC_DESCRIPTOR_SET, 0)
        self.decorate(var_ubo, DEC_BINDING, 0)
        ptr_mat4 = self.type_ptr(SC_UNIFORM, self.t_mat4)
        ptr_vec4 = self.type_ptr(SC_UNIFORM, self.t_vec4)
        return var_ubo, ptr_mat4, ptr_vec4

    def add_push_constants(self) -> tuple[int, int, int]:
        """Adds DrawPushConstants (128 B: mat4 model, 4x vec4) and returns (var_id, ptr_mat4_pc, ptr_vec4_pc)."""
        t_pc = self.type_struct([self.t_mat4, self.t_vec4, self.t_vec4, self.t_vec4, self.t_vec4])
        self.decorate(t_pc, DEC_BLOCK)
        self.member_decorate(t_pc, 0, DEC_COL_MAJOR)
        self.member_decorate(t_pc, 0, DEC_OFFSET, 0)
        self.member_decorate(t_pc, 0, DEC_MATRIX_STRIDE, 16)
        self.member_decorate(t_pc, 1, DEC_OFFSET, 64)
        self.member_decorate(t_pc, 2, DEC_OFFSET, 80)
        self.member_decorate(t_pc, 3, DEC_OFFSET, 96)
        self.member_decorate(t_pc, 4, DEC_OFFSET, 112)
        ptr_pc = self.type_ptr(SC_PUSH_CONSTANT, t_pc)
        var_pc = self.global_var(ptr_pc, SC_PUSH_CONSTANT)
        ptr_mat4 = self.type_ptr(SC_PUSH_CONSTANT, self.t_mat4)
        ptr_vec4 = self.type_ptr(SC_PUSH_CONSTANT, self.t_vec4)
        return var_pc, ptr_mat4, ptr_vec4

    def add_post_push_constants(self) -> tuple[int, int]:
        """Adds PostPushConstants (16 B: vec4 post_params) and returns (var_id, ptr_vec4_pc)."""
        t_pc = self.type_struct([self.t_vec4])
        self.decorate(t_pc, DEC_BLOCK)
        self.member_decorate(t_pc, 0, DEC_OFFSET, 0)
        ptr_pc = self.type_ptr(SC_PUSH_CONSTANT, t_pc)
        var_pc = self.global_var(ptr_pc, SC_PUSH_CONSTANT)
        ptr_vec4 = self.type_ptr(SC_PUSH_CONSTANT, self.t_vec4)
        return var_pc, ptr_vec4

    def unpack_reversed_z_depth(self, depth_buf: int) -> tuple[int, int]:
        """Unpacks Reversed-Z depth from partitioned VkViewport ranges: world [0.00, 0.90], always_on_top [0.90, 1.00]."""
        c_split = self.const_f32(0.90)
        c_inv_w = self.const_f32(1.0 / 0.90)
        c_inv_t = self.const_f32(1.0 / 0.10)
        is_top = self.emit_res(OP_FORD_GREATER_THAN, self.t_bool, depth_buf, c_split)
        d_world = self.emit_res(OP_FMUL, self.t_f32, depth_buf, c_inv_w)
        d_top = self.emit_res(OP_FMUL, self.t_f32, self.emit_res(OP_FSUB, self.t_f32, depth_buf, c_split), c_inv_t)
        d_ndc = self.emit_res(OP_SELECT, self.t_f32, is_top, d_top, d_world)
        return d_ndc, is_top

    def reconstruct_view_pos(self, uv: int, depth_buf: int, p00: int, p11: int, p22: int, p32: int,
                             c_f1: int, c_f2: int, c_eps: int) -> tuple[int, int, int]:
        """Reconstructs RH view-space pos (x_v, y_v, z_v < 0), positive linear depth, and always_on_top layer flag."""
        # SRC: src/scene/runtime_camera.cpp:216-220 (proj[0]=f/asp, proj[5]=-f, proj[10]=n/(f-n), proj[14]=n*f/(f-n))
        depth_ndc, is_top = self.unpack_reversed_z_depth(depth_buf)
        denom = self.emit_res(OP_EXT_INST, self.t_f32, self.glsl_id, GLSL_FMAX,
                              self.emit_res(OP_FADD, self.t_f32, depth_ndc, p22), c_eps)
        depth_lin = self.emit_res(OP_FDIV, self.t_f32, p32, denom)
        u = self.emit_res(OP_COMPOSITE_EXTRACT, self.t_f32, uv, 0)
        v = self.emit_res(OP_COMPOSITE_EXTRACT, self.t_f32, uv, 1)
        ndc_x = self.emit_res(OP_FSUB, self.t_f32, self.emit_res(OP_FMUL, self.t_f32, u, c_f2), c_f1)
        ndc_y = self.emit_res(OP_FSUB, self.t_f32, self.emit_res(OP_FMUL, self.t_f32, v, c_f2), c_f1)
        vx = self.emit_res(OP_FDIV, self.t_f32, self.emit_res(OP_FMUL, self.t_f32, ndc_x, depth_lin), p00)
        vy = self.emit_res(OP_FDIV, self.t_f32, self.emit_res(OP_FMUL, self.t_f32, ndc_y, depth_lin), p11)
        vz = self.emit_res(OP_FNEGATE, self.t_f32, depth_lin)
        pos3 = self.emit_res(OP_COMPOSITE_CONSTRUCT, self.t_vec3, vx, vy, vz)
        return pos3, depth_lin, is_top

    def safe_normalize_vec3(self, v3: int, fallback_v3: int, c_eps: int) -> int:
        dot_v = self.emit_res(OP_DOT, self.t_f32, v3, v3)
        gt = self.emit_res(OP_FORD_GREATER_THAN, self.t_bool, dot_v, c_eps)
        gt3 = self.emit_res(OP_COMPOSITE_CONSTRUCT, self.t_bvec3, gt, gt, gt)
        norm_v = self.emit_res(OP_EXT_INST, self.t_vec3, self.glsl_id, GLSL_NORMALIZE, v3)
        return self.emit_res(OP_SELECT, self.t_vec3, gt3, norm_v, fallback_v3)

    def build(self) -> list[int]:
        words: list[int] = [
            SPIRV_MAGIC,
            SPIRV_VERSION_1_0,
            0,
            self.next_id,
            0,
        ]
        words += self.inst(OP_CAPABILITY, 1)  # Shader
        words += self.inst(OP_EXT_INST_IMPORT, self.glsl_id, *encode_string("GLSL.std.450"))
        words += self.inst(OP_MEMORY_MODEL, 0, 1)  # Logical GLSL450
        words += self.inst(OP_ENTRY_POINT, self.exec_model, self.main_id, *encode_string("main"), *self.interface_ids)
        if self.exec_model == 4:  # Fragment
            words += self.inst(OP_EXECUTION_MODE, self.main_id, 7)  # OriginUpperLeft
        for d in self.decorations:
            words += d
        for t in self.types_consts_vars:
            words += t
        label_id = self.alloc()
        words[3] = self.next_id  # update bound
        words += self.inst(OP_FUNCTION, self.t_void, self.main_id, 0, self.t_fn_void)
        words += self.inst(OP_LABEL, label_id)
        for b in self.body:
            words += b
        words += self.inst(OP_RETURN)
        words += self.inst(OP_FUNCTION_END)
        return words


def build_scene3d_vert() -> list[int]:
    b = SpvBuilder(exec_model=0)
    c_f0 = b.const_f32(0.0)
    c_f1 = b.const_f32(1.0)
    c_eps = b.const_f32(1e-8)
    c_up = b.const_composite(b.t_vec3, [c_f0, c_f1, c_f0])
    c_fwd = b.const_composite(b.t_vec3, [c_f0, c_f0, c_f1])

    # Inputs
    ptr_in_v3 = b.type_ptr(SC_INPUT, b.t_vec3)
    ptr_in_v2 = b.type_ptr(SC_INPUT, b.t_vec2)
    in_pos = b.global_var(ptr_in_v3, SC_INPUT, True)
    in_nrm = b.global_var(ptr_in_v3, SC_INPUT, True)
    in_uv0 = b.global_var(ptr_in_v2, SC_INPUT, True)
    in_uv1 = b.global_var(ptr_in_v2, SC_INPUT, True)
    in_uvl = b.global_var(ptr_in_v2, SC_INPUT, True)
    b.decorate(in_pos, DEC_LOCATION, 0)
    b.decorate(in_nrm, DEC_LOCATION, 1)
    b.decorate(in_uv0, DEC_LOCATION, 2)
    b.decorate(in_uv1, DEC_LOCATION, 3)
    b.decorate(in_uvl, DEC_LOCATION, 4)

    # Outputs: gl_PerVertex + varyings
    t_per_vert = b.type_struct([b.t_vec4])
    b.decorate(t_per_vert, DEC_BLOCK)
    b.member_decorate(t_per_vert, 0, DEC_BUILTIN, BUILTIN_POSITION)
    ptr_out_pv = b.type_ptr(SC_OUTPUT, t_per_vert)
    ptr_out_v4 = b.type_ptr(SC_OUTPUT, b.t_vec4)
    ptr_out_v3 = b.type_ptr(SC_OUTPUT, b.t_vec3)
    ptr_out_v2 = b.type_ptr(SC_OUTPUT, b.t_vec2)
    out_pv = b.global_var(ptr_out_pv, SC_OUTPUT, True)
    out_vn = b.global_var(ptr_out_v3, SC_OUTPUT, True)
    out_uv0 = b.global_var(ptr_out_v2, SC_OUTPUT, True)
    out_uv1 = b.global_var(ptr_out_v2, SC_OUTPUT, True)
    out_uvl = b.global_var(ptr_out_v2, SC_OUTPUT, True)
    out_wn = b.global_var(ptr_out_v3, SC_OUTPUT, True)
    out_wp = b.global_var(ptr_out_v3, SC_OUTPUT, True)
    b.decorate(out_vn, DEC_LOCATION, 0)
    b.decorate(out_uv0, DEC_LOCATION, 1)
    b.decorate(out_uv1, DEC_LOCATION, 2)
    b.decorate(out_uvl, DEC_LOCATION, 3)
    b.decorate(out_wn, DEC_LOCATION, 4)
    b.decorate(out_wp, DEC_LOCATION, 5)

    var_ubo, ptr_u_mat4, _ = b.add_scene_ubo()
    var_pc, ptr_pc_mat4, _ = b.add_push_constants()

    # Load model, view, view_proj
    p_model = b.emit_res(OP_ACCESS_CHAIN, ptr_pc_mat4, var_pc, b.c_i0)
    m_model = b.emit_res(OP_LOAD, b.t_mat4, p_model)
    p_view = b.emit_res(OP_ACCESS_CHAIN, ptr_u_mat4, var_ubo, b.c_i0)
    m_view = b.emit_res(OP_LOAD, b.t_mat4, p_view)
    p_vp = b.emit_res(OP_ACCESS_CHAIN, ptr_u_mat4, var_ubo, b.c_i2)
    m_vp = b.emit_res(OP_LOAD, b.t_mat4, p_vp)

    # worldPos = model * vec4(inPos, 1.0); gl_Position = view_proj * worldPos
    pos3 = b.emit_res(OP_LOAD, b.t_vec3, in_pos)
    pos4 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, pos3, c_f1)
    world_pos = b.emit_res(OP_MATRIX_TIMES_VECTOR, b.t_vec4, m_model, pos4)
    clip_pos = b.emit_res(OP_MATRIX_TIMES_VECTOR, b.t_vec4, m_vp, world_pos)
    p_gl_pos = b.emit_res(OP_ACCESS_CHAIN, ptr_out_v4, out_pv, b.c_i0)
    b.emit(OP_STORE, p_gl_pos, clip_pos)

    # worldNormal = safe_normalize((model * vec4(inNormal, 0.0)).xyz)
    nrm3 = b.emit_res(OP_LOAD, b.t_vec3, in_nrm)
    nrm4 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, nrm3, c_f0)
    wn4 = b.emit_res(OP_MATRIX_TIMES_VECTOR, b.t_vec4, m_model, nrm4)
    wn3_raw = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, wn4, wn4, 0, 1, 2)
    wn3 = b.safe_normalize_vec3(wn3_raw, c_up, c_eps)

    # viewNormal = safe_normalize((view * vec4(worldNormal, 0.0)).xyz)
    wn4_unit = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, wn3, c_f0)
    vn4 = b.emit_res(OP_MATRIX_TIMES_VECTOR, b.t_vec4, m_view, wn4_unit)
    vn3_raw = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, vn4, vn4, 0, 1, 2)
    vn3 = b.safe_normalize_vec3(vn3_raw, c_fwd, c_eps)

    b.emit(OP_STORE, out_vn, vn3)
    b.emit(OP_STORE, out_wn, wn3)
    wp3 = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, world_pos, world_pos, 0, 1, 2)
    b.emit(OP_STORE, out_wp, wp3)
    b.emit(OP_STORE, out_uv0, b.emit_res(OP_LOAD, b.t_vec2, in_uv0))
    b.emit(OP_STORE, out_uv1, b.emit_res(OP_LOAD, b.t_vec2, in_uv1))
    b.emit(OP_STORE, out_uvl, b.emit_res(OP_LOAD, b.t_vec2, in_uvl))
    return b.build()


def build_scene3d_frag() -> list[int]:
    b = SpvBuilder(exec_model=4)
    c_f0 = b.const_f32(0.0)
    c_f05 = b.const_f32(0.5)
    c_fm05 = b.const_f32(-0.5)
    c_f1 = b.const_f32(1.0)
    c_f15 = b.const_f32(1.5)
    c_f2 = b.const_f32(2.0)
    c_f25 = b.const_f32(2.5)
    c_f35 = b.const_f32(3.5)
    c_f45 = b.const_f32(4.5)
    c_f55 = b.const_f32(5.5)
    c_aeps = b.const_f32(0.004)
    c_fm0001 = b.const_f32(-0.001)
    c_eps = b.const_f32(1e-8)
    t_bvec2 = b.type_vector(b.t_bool, 2)
    c_zero3 = b.const_composite(b.t_vec3, [c_f0, c_f0, c_f0])
    c_up = b.const_composite(b.t_vec3, [c_f0, c_f1, c_f0])
    c_fwd = b.const_composite(b.t_vec3, [c_f0, c_f0, c_f1])

    # Inputs
    ptr_in_bool = b.type_ptr(SC_INPUT, b.t_bool)
    ptr_in_v3 = b.type_ptr(SC_INPUT, b.t_vec3)
    ptr_in_v2 = b.type_ptr(SC_INPUT, b.t_vec2)
    in_ff = b.global_var(ptr_in_bool, SC_INPUT, True)
    in_vn = b.global_var(ptr_in_v3, SC_INPUT, True)
    in_uv0 = b.global_var(ptr_in_v2, SC_INPUT, True)
    in_uv1 = b.global_var(ptr_in_v2, SC_INPUT, True)
    in_uvl = b.global_var(ptr_in_v2, SC_INPUT, True)
    in_wn = b.global_var(ptr_in_v3, SC_INPUT, True)
    in_wp = b.global_var(ptr_in_v3, SC_INPUT, True)
    b.decorate(in_ff, DEC_BUILTIN, BUILTIN_FRONT_FACING)
    b.decorate(in_vn, DEC_LOCATION, 0)
    b.decorate(in_uv0, DEC_LOCATION, 1)
    b.decorate(in_uv1, DEC_LOCATION, 2)
    b.decorate(in_uvl, DEC_LOCATION, 3)
    b.decorate(in_wn, DEC_LOCATION, 4)
    b.decorate(in_wp, DEC_LOCATION, 5)

    # Outputs (MRT: Color + View-Space Normals)
    ptr_out_v4 = b.type_ptr(SC_OUTPUT, b.t_vec4)
    out_col = b.global_var(ptr_out_v4, SC_OUTPUT, True)
    out_nrm = b.global_var(ptr_out_v4, SC_OUTPUT, True)
    b.decorate(out_col, DEC_LOCATION, 0)
    b.decorate(out_nrm, DEC_LOCATION, 1)

    var_ubo, ptr_u_mat4, ptr_u_vec4 = b.add_scene_ubo()
    var_pc, _, ptr_pc_vec4 = b.add_push_constants()

    # Samplers (set=0, binding=1: sun CSM atlas, binding=2: local Omni/Spot shadow atlas; set=1, binding=0,1,2: albedo, detail, lightmap)
    t_img = b.type_image_2d()
    t_samp_img = b.type_sampled_image(t_img)
    ptr_samp = b.type_ptr(SC_UNIFORM_CONSTANT, t_samp_img)
    s_shadow = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    b.decorate(s_shadow, DEC_DESCRIPTOR_SET, 0)
    b.decorate(s_shadow, DEC_BINDING, 1)
    s_local_shadow = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    b.decorate(s_local_shadow, DEC_DESCRIPTOR_SET, 0)
    b.decorate(s_local_shadow, DEC_BINDING, 2)
    s_albedo = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    s_detail = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    s_lmap = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    for idx, s in enumerate([s_albedo, s_detail, s_lmap]):
        b.decorate(s, DEC_DESCRIPTOR_SET, 1)
        b.decorate(s, DEC_BINDING, idx)

    # Load material_params & state_params
    p_mp = b.emit_res(OP_ACCESS_CHAIN, ptr_pc_vec4, var_pc, b.c_i1)
    mp = b.emit_res(OP_LOAD, b.t_vec4, p_mp)
    mp_x = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, mp, 0)  # use_lightmap
    mp_y = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, mp, 1)  # >1.5 => detail add, 0.5..1.5 => detail mul, <0 => -env_reflect_strength
    mp_z = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, mp, 2)  # is_terrain
    mp_w = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, mp, 3)  # is_sky (< -0.5 => sky/unlit)

    # World pos, normal (two-sided flip via gl_FrontFacing for CullMode::None), camera pos & reflection UV
    # SRC: ChromeEngine2.c:295053 (TexGen), 296120 (CubeMap), Data/materials/Templates/@Glass1_CUBEENV.mtt:30-40, RE-039B
    wp = b.emit_res(OP_LOAD, b.t_vec3, in_wp)
    wn_raw = b.safe_normalize_vec3(b.emit_res(OP_LOAD, b.t_vec3, in_wn), c_up, c_eps)
    ff = b.emit_res(OP_LOAD, b.t_bool, in_ff)
    ff3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, ff, ff, ff)
    wn = b.emit_res(OP_SELECT, b.t_vec3, ff3, wn_raw, b.emit_res(OP_FNEGATE, b.t_vec3, wn_raw))
    p_cam = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i3)
    cam4 = b.emit_res(OP_LOAD, b.t_vec4, p_cam)
    cam_xyz = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, cam4, cam4, 0, 1, 2)
    delta_p = b.emit_res(OP_FSUB, b.t_vec3, wp, cam_xyz)
    view_dir = b.safe_normalize_vec3(delta_p, c_fwd, c_eps)
    two_ndoti = b.emit_res(OP_FMUL, b.t_f32, c_f2, b.emit_res(OP_DOT, b.t_f32, view_dir, wn))
    refl_v = b.emit_res(OP_FSUB, b.t_vec3, view_dir, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, wn, two_ndoti))
    refl_u = b.emit_res(OP_FADD, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, refl_v, 0), c_f05), c_f05)
    refl_y = b.emit_res(OP_FADD, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, refl_v, 1), c_f05), c_f05)
    env_uv = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec2, refl_u, refl_y)
    use_env = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, mp_y, c_fm0001)
    use_env2 = b.emit_res(OP_COMPOSITE_CONSTRUCT, t_bvec2, use_env, use_env)

    # Decode packed mp_x = use_lightmap (bit 0) | (light_type_mask << 1) (bits 1..6) | (tmu0_env_texgen << 7) (bit 7)
    # | (tex_mod_on_detail << 8) (bit 8) | (use_vertex_diffuse_uv1 << 9) (bit 9) | (detail_mul_with_si << 10) (bit 10)
    # SRC: ChromeEngine2.c:293306-293409, 294309, 294845, 295053-295092 (TexGen), 39199-39201 (FUN_1003af90),
    #      322469-322590 (FUN_102454d0 SetTexMod per TMU), Data/Materials/Templates/_Grass.mtt:23-24,
    #      Data/materials/Templates/Tex2_Lightmap_AlphaEnv&SI.psh:11, Tex2_Lightmap_AlphaSI.psh:9 (mul r0, t0, t1)
    c_i128 = b.const_i32(128)
    c_i256 = b.const_i32(256)
    c_i512 = b.const_i32(512)
    c_i1024 = b.const_i32(1024)
    c_i2048 = b.const_i32(2048)
    c_i15 = b.const_i32(15)
    c_i16 = b.const_i32(16)
    c_i127 = b.const_i32(127)
    c_i63 = b.const_i32(63)
    c_inv15 = b.const_f32(1.0 / 15.0)
    mp_x_i = b.emit_res(OP_CONVERT_F_TO_S, b.t_i32, b.emit_res(OP_FADD, b.t_f32, mp_x, c_f05))
    cond_lm = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mp_x_i, b.c_i1), b.c_i0)
    mat_light_mask_i = b.emit_res(OP_BITWISE_AND, b.t_i32, b.emit_res(OP_SHIFT_RIGHT_LOGICAL, b.t_i32, mp_x_i, b.c_i1), c_i63)
    use_tmu0_env = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mp_x_i, c_i128), b.c_i0)
    use_tmu0_env2 = b.emit_res(OP_COMPOSITE_CONSTRUCT, t_bvec2, use_tmu0_env, use_tmu0_env)
    use_detail_texmod = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mp_x_i, c_i256), b.c_i0)
    use_detail_texmod2 = b.emit_res(OP_COMPOSITE_CONSTRUCT, t_bvec2, use_detail_texmod, use_detail_texmod)
    use_vdiff_uv1 = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mp_x_i, c_i512), b.c_i0)
    use_vdiff_uv1_3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, use_vdiff_uv1, use_vdiff_uv1, use_vdiff_uv1)
    use_detail_mul_si = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mp_x_i, c_i1024), b.c_i0)
    use_detail_mul_si3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, use_detail_mul_si, use_detail_mul_si, use_detail_mul_si)
    # Etap 10.1 Specular decode: bit 11 = has_specular_mask (SpecularMask.psh), bits 12..15 = spec_str/15, bits 16..22 = spec_pow/2
    # SRC: ChromeEngine2.c:294222-294241 (SpecularColor/SpecularPow), Data/materials/Templates/SpecularMask.psh:14
    has_spec_mask = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mp_x_i, c_i2048), b.c_i0)
    spec_str_i = b.emit_res(OP_BITWISE_AND, b.t_i32, b.emit_res(OP_SHIFT_RIGHT_LOGICAL, b.t_i32, mp_x_i, b.c_i12), c_i15)
    spec_strength = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_CONVERT_S_TO_F, b.t_f32, spec_str_i), c_inv15)
    spec_pow_i = b.emit_res(OP_BITWISE_AND, b.t_i32, b.emit_res(OP_SHIFT_RIGHT_LOGICAL, b.t_i32, mp_x_i, c_i16), c_i127)
    spec_pow_raw = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_CONVERT_S_TO_F, b.t_f32, spec_pow_i), c_f2)
    spec_pow = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, spec_pow_raw, c_f1)

    # Decode packed mp_z = is_terrain (bit 0) | (tmu0_planar_texgen << 1) (bit 1)
    # | (detail_planar_texgen << 2) (bit 2) | (dual_uv_scale_mode << 3) (bit 3)
    # | (detail_uses_uv0 << 4) (bit 4: Stream() TexCoord maps detail TMU to SS_TEXCOORD0)
    # | (tmu0_uses_uv1 << 5) (bit 5: Stream() TexCoord maps TMU0 to SS_TEXCOORD1)
    # | (fog_mode << 6) (bits 6..7: 0=Normal, 1=NoFog, 2=BlackFog) | (is_opaque_alpha << 8) (bit 8)
    # SRC: ChromeEngine2.c:293655-293669 (FUN_10226b30 s_TexCoord), 295632-295652 (FUN_102285a0),
    #      295053-295092 (TexGen), 321318-321341 (FUN_10243340 case 1),
    #      322469-322745 (FUN_102454d0/FUN_102457c0 CalcTexMods), Data/materials/Templates/_PowierzchniaPozioma.mtt:18-29,
    #      Data/Materials/Templates/_Pulsowanie.mtt:13, Data/Materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:11-52
    c_i3 = b.const_i32(3)
    c_i6 = b.const_i32(6)
    c_i32 = b.const_i32(32)
    mp_z_i = b.emit_res(OP_CONVERT_F_TO_S, b.t_i32, b.emit_res(OP_FADD, b.t_f32, mp_z, c_f05))
    cond_terr = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mp_z_i, b.c_i1), b.c_i0)
    use_tmu0_planar = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mp_z_i, b.c_i2), b.c_i0)
    use_tmu0_planar2 = b.emit_res(OP_COMPOSITE_CONSTRUCT, t_bvec2, use_tmu0_planar, use_tmu0_planar)
    use_detail_planar = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mp_z_i, b.c_i4), b.c_i0)
    use_detail_planar2 = b.emit_res(OP_COMPOSITE_CONSTRUCT, t_bvec2, use_detail_planar, use_detail_planar)
    use_dual_uv_scale = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mp_z_i, b.c_i8), b.c_i0)
    use_dual_uv_scale2 = b.emit_res(OP_COMPOSITE_CONSTRUCT, t_bvec2, use_dual_uv_scale, use_dual_uv_scale)
    use_detail_uv0 = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mp_z_i, c_i16), b.c_i0)
    use_detail_uv0_2 = b.emit_res(OP_COMPOSITE_CONSTRUCT, t_bvec2, use_detail_uv0, use_detail_uv0)
    use_tmu0_uv1 = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mp_z_i, c_i32), b.c_i0)
    use_tmu0_uv1_2 = b.emit_res(OP_COMPOSITE_CONSTRUCT, t_bvec2, use_tmu0_uv1, use_tmu0_uv1)
    fog_mode_i = b.emit_res(OP_BITWISE_AND, b.t_i32, b.emit_res(OP_SHIFT_RIGHT_LOGICAL, b.t_i32, mp_z_i, c_i6), c_i3)
    is_opaque_a = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mp_z_i, c_i256), b.c_i0)

    # Load state_params early: xy = (alpha_op, alpha_ref), zw = TexMod 2D affine cross-terms (m10=dU'/dV, m01=dV'/dU)
    # SRC: ChromeEngine2.c:322592-322745 (FUN_102457c0 CalcTexMods), Data/Materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:26-43
    p_sp = b.emit_res(OP_ACCESS_CHAIN, ptr_pc_vec4, var_pc, b.c_i2)
    sp = b.emit_res(OP_LOAD, b.t_vec4, p_sp)
    sp_aop = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, sp, 0)   # alpha_op (0..6)
    sp_aref = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, sp, 1)  # alpha_ref (0..1)
    uv_cross = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec2, sp, sp, 2, 3)

    # Sample textures (apply TexGen("planar") = wp.xz + 2D affine TexMod on TMU0 and/or detail TMU; or reflection env_uv)
    # SRC: ChromeEngine2.c:293655-293669 (FUN_10226b30 s_TexCoord), 295632-295652 (FUN_102285a0),
    #      295053-295092 (TexGen), 321318-321341 (FUN_10243340 case 1),
    #      295429 (TexMod), 322460-322745 (FUN_102454d0/FUN_102457c0 CalcTexMods),
    #      Data/Materials/Templates/_PowierzchniaPozioma.mtt:18-29, _ColorMap.mtt:24, _Pulsowanie.mtt:13,32-33, RE-039B
    p_uvt = b.emit_res(OP_ACCESS_CHAIN, ptr_pc_vec4, var_pc, b.c_i4)
    uvt = b.emit_res(OP_LOAD, b.t_vec4, p_uvt)
    uv_scroll = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec2, uvt, uvt, 0, 1)
    uv_scale = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec2, uvt, uvt, 2, 3)
    planar_uv = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec2, wp, wp, 0, 2)
    uv0_raw = b.emit_res(OP_LOAD, b.t_vec2, in_uv0)
    uv1 = b.emit_res(OP_LOAD, b.t_vec2, in_uv1)
    uvl = b.emit_res(OP_LOAD, b.t_vec2, in_uvl)
    uv0_src_mesh = b.emit_res(OP_SELECT, b.t_vec2, use_tmu0_uv1_2, uv1, uv0_raw)
    uv0_base = b.emit_res(OP_SELECT, b.t_vec2, use_tmu0_planar2, planar_uv, uv0_src_mesh)
    detail_src_mesh = b.emit_res(OP_SELECT, b.t_vec2, use_detail_uv0_2, uv0_raw, uv1)
    detail_base_nondual = b.emit_res(OP_SELECT, b.t_vec2, use_detail_planar2, planar_uv, detail_src_mesh)
    detail_base_dual = b.emit_res(OP_SELECT, b.t_vec2, use_detail_planar2, planar_uv, detail_src_mesh)
    uv0_yx = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec2, uv0_base, uv0_base, 1, 0)
    detail_yx = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec2, detail_base_nondual, detail_base_nondual, 1, 0)
    uv0_lin = b.emit_res(OP_FADD, b.t_vec2, b.emit_res(OP_FMUL, b.t_vec2, uv0_base, uv_scale), b.emit_res(OP_FMUL, b.t_vec2, uv0_yx, uv_cross))
    detail_lin = b.emit_res(OP_FADD, b.t_vec2, b.emit_res(OP_FMUL, b.t_vec2, detail_base_nondual, uv_scale), b.emit_res(OP_FMUL, b.t_vec2, detail_yx, uv_cross))
    uv0_mod_nondual = b.emit_res(OP_FADD, b.t_vec2, uv0_lin, uv_scroll)
    detail_mod_nondual = b.emit_res(OP_FADD, b.t_vec2, detail_lin, uv_scroll)
    uv0_nondual = b.emit_res(OP_SELECT, b.t_vec2, use_detail_texmod2, uv0_base, uv0_mod_nondual)
    detail_nondual = b.emit_res(OP_SELECT, b.t_vec2, use_detail_texmod2, detail_mod_nondual, detail_base_nondual)
    uv0_dual = b.emit_res(OP_FMUL, b.t_vec2, uv0_base, uv_scale)
    detail_dual = b.emit_res(OP_FMUL, b.t_vec2, detail_base_dual, uv_scroll)
    uv0_eff = b.emit_res(OP_SELECT, b.t_vec2, use_dual_uv_scale2, uv0_dual, uv0_nondual)
    uv0 = b.emit_res(OP_SELECT, b.t_vec2, use_tmu0_env2, env_uv, uv0_eff)
    detail_uv_base = b.emit_res(OP_SELECT, b.t_vec2, use_dual_uv_scale2, detail_dual, detail_nondual)
    detail_uv_eff = b.emit_res(OP_SELECT, b.t_vec2, use_env2, env_uv, detail_uv_base)
    albedo = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, b.emit_res(OP_LOAD, t_samp_img, s_albedo), uv0)
    detail = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, b.emit_res(OP_LOAD, t_samp_img, s_detail), detail_uv_eff)
    lmap = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, b.emit_res(OP_LOAD, t_samp_img, s_lmap), uvl)

    albedo_rgb_raw = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, albedo, albedo, 0, 1, 2)
    albedo_a_raw = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, albedo, 3)
    # Per-vertex diffuse brightness (uv1.x) & distance alpha fade (uv1.y) for CGrass (SS_DIFFUSE)
    # SRC: Data/Materials/Templates/_Grass.mtt:23-24, ChromeEngine2.c:41600-41601 (DiskGrassInstance::brightness)
    vdiff_b = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, uv1, 0)
    vdiff_a = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, uv1, 1)
    albedo_rgb = b.emit_res(OP_SELECT, b.t_vec3, use_vdiff_uv1_3,
                            b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, albedo_rgb_raw, vdiff_b),
                            albedo_rgb_raw)
    albedo_a = b.emit_res(OP_SELECT, b.t_f32, use_vdiff_uv1,
                          b.emit_res(OP_FMUL, b.t_f32, albedo_a_raw, vdiff_a),
                          albedo_a_raw)
    detail_rgb = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, detail, detail, 0, 1, 2)
    lmap_rgb = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, lmap, lmap, 0, 1, 2)

    # Per-draw RGBA tint (D3DRS_TEXTUREFACTOR / CMeshObject::meshColor / FX q.colorRgba)
    # SRC: ChromeEngine2.c:322330-322455 (FUN_10244ff0 SetColorGen), RE-039A #1 & #5
    p_tint = b.emit_res(OP_ACCESS_CHAIN, ptr_pc_vec4, var_pc, b.c_i3)
    tint = b.emit_res(OP_LOAD, b.t_vec4, p_tint)
    tint_rgb = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, tint, tint, 0, 1, 2)
    tint_a = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, tint, 3)
    eff_a = b.emit_res(OP_FMUL, b.t_f32, albedo_a, tint_a)

    # Alpha-Test (RE-008 / RE-039A #5): evaluate pass condition AFTER tint alpha modulation, discard if !pass
    a_gt = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, eff_a, sp_aref)
    a_ge = b.emit_res(OP_FORD_GREATER_THAN_EQUAL, b.t_bool, eff_a, sp_aref)
    a_lt = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, eff_a, sp_aref)
    a_le = b.emit_res(OP_FORD_LESS_THAN_EQUAL, b.t_bool, eff_a, sp_aref)
    a_diff = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FABS, b.emit_res(OP_FSUB, b.t_f32, eff_a, sp_aref))
    a_eq = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, a_diff, c_aeps)
    a_ne = b.emit_res(OP_LOGICAL_NOT, b.t_bool, a_eq)

    has_atest = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, sp_aop, c_f05)
    is_op1 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, sp_aop, c_f15)
    is_op2 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, sp_aop, c_f25)
    is_op3 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, sp_aop, c_f35)
    is_op4 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, sp_aop, c_f45)
    is_op5 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, sp_aop, c_f55)

    p56 = b.emit_res(OP_SELECT, b.t_bool, is_op5, a_eq, a_ne)
    p46 = b.emit_res(OP_SELECT, b.t_bool, is_op4, a_le, p56)
    p36 = b.emit_res(OP_SELECT, b.t_bool, is_op3, a_lt, p46)
    p26 = b.emit_res(OP_SELECT, b.t_bool, is_op2, a_ge, p36)
    a_pass = b.emit_res(OP_SELECT, b.t_bool, is_op1, a_gt, p26)
    a_fail = b.emit_res(OP_LOGICAL_NOT, b.t_bool, a_pass)
    do_kill = b.emit_res(OP_LOGICAL_AND, b.t_bool, has_atest, a_fail)

    kill_lbl = b.alloc()
    merge_lbl = b.alloc()
    b.emit(OP_SELECTION_MERGE, merge_lbl, 0)
    b.emit(OP_BRANCH_CONDITIONAL, do_kill, kill_lbl, merge_lbl)
    b.emit(OP_LABEL, kill_lbl)
    b.emit(OP_KILL)
    b.emit(OP_LABEL, merge_lbl)

    # baseRgb: detail mul2x (2.5 < mp_y <= 3.5: D3DTOP_MODULATE2X), detail add (1.5 < mp_y <= 2.5: D3DTOP_ADD),
    # detail multiply (0.5 < mp_y <= 1.5), AlphaSiNoise (4.0) / AlphaSi (5.0) / AlphaSiBx2Noise (7.0) / AlphaSiBx2 (8.0),
    # PostLightmapMulAdd (6.0), detail sub tex-cur (8.5 < mp_y <= 9.5: D3DTOP_SUBTRACT) / cur-tex (mp_y > 9.5),
    # reflection envmap blend (mp_y < 0: D3DTOP_BLENDDIFFUSEALPHA), or raw albedo
    # SRC: ChromeEngine2.c:295499-295545 (ColorOp), 322301-322305 (FUN_10244b60), 294845 (PixelShader),
    #      Data/Materials/sky/Kosmos1024.mat:29 (ColorOp("sub", "texture", "current", "current")),
    #      Data/materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:37, @Glass1_CUBEENV.mtt:34,
    #      Sterowka.psh:25-33, Tex_Lightmap_AlphaSINoise.psh:9-13, LightmapMask.psh:15-17,
    #      Tex_Lightmap_AlphaSISin.psh:6-9, Tex_Lightmap_AlphaEnv&SI.psh:10-16, Tex_Lightmap_AlphaEnv&SISin.psh:9-15, RE-039B
    c_f65 = b.const_f32(6.5)
    c_f75 = b.const_f32(7.5)
    c_f85 = b.const_f32(8.5)
    c_f95 = b.const_f32(9.5)
    albedo_x_detail = b.emit_res(OP_FMUL, b.t_vec3, albedo_rgb, detail_rgb)
    albedo_x_detail_2x = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, albedo_x_detail, c_f2)
    albedo_p_detail = b.emit_res(OP_FADD, b.t_vec3, albedo_rgb, detail_rgb)
    detail_m_albedo_raw = b.emit_res(OP_FSUB, b.t_vec3, detail_rgb, albedo_rgb)
    detail_m_albedo = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FMAX, detail_m_albedo_raw, c_zero3)
    albedo_m_detail_raw = b.emit_res(OP_FSUB, b.t_vec3, albedo_rgb, detail_rgb)
    albedo_m_detail = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FMAX, albedo_m_detail_raw, c_zero3)
    is_post_mul_add = b.emit_res(OP_LOGICAL_AND, b.t_bool,
                                 b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, mp_y, c_f55),
                                 b.emit_res(OP_FORD_LESS_THAN_EQUAL, b.t_bool, mp_y, c_f65))
    is_post_mul_add3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_post_mul_add, is_post_mul_add, is_post_mul_add)
    is_alpha_si_noise = b.emit_res(OP_LOGICAL_AND, b.t_bool,
                                   b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, mp_y, c_f35),
                                   b.emit_res(OP_FORD_LESS_THAN_EQUAL, b.t_bool, mp_y, c_f45))
    is_alpha_si_pure = b.emit_res(OP_LOGICAL_AND, b.t_bool,
                                  b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, mp_y, c_f45),
                                  b.emit_res(OP_FORD_LESS_THAN_EQUAL, b.t_bool, mp_y, c_f55))
    is_alpha_si_bx2_noise = b.emit_res(OP_LOGICAL_AND, b.t_bool,
                                       b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, mp_y, c_f65),
                                       b.emit_res(OP_FORD_LESS_THAN_EQUAL, b.t_bool, mp_y, c_f75))
    is_alpha_si_bx2_pure = b.emit_res(OP_LOGICAL_AND, b.t_bool,
                                      b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, mp_y, c_f75),
                                      b.emit_res(OP_FORD_LESS_THAN_EQUAL, b.t_bool, mp_y, c_f85))
    is_detail_sub_tex_cur = b.emit_res(OP_LOGICAL_AND, b.t_bool,
                                       b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, mp_y, c_f85),
                                       b.emit_res(OP_FORD_LESS_THAN_EQUAL, b.t_bool, mp_y, c_f95))
    is_detail_sub_cur_tex = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, mp_y, c_f95)
    is_detail_sub = b.emit_res(OP_LOGICAL_OR, b.t_bool, is_detail_sub_tex_cur, is_detail_sub_cur_tex)
    is_alpha_si_bx2 = b.emit_res(OP_LOGICAL_OR, b.t_bool, is_alpha_si_bx2_noise, is_alpha_si_bx2_pure)
    is_alpha_si_tfactor = b.emit_res(OP_LOGICAL_OR, b.t_bool, is_alpha_si_pure, is_alpha_si_bx2_pure)
    is_alpha_si = b.emit_res(OP_LOGICAL_OR, b.t_bool,
                             b.emit_res(OP_LOGICAL_OR, b.t_bool, is_alpha_si_noise, is_alpha_si_pure),
                             is_alpha_si_bx2)
    not_special_detail = b.emit_res(OP_FORD_LESS_THAN_EQUAL, b.t_bool, mp_y, c_f35)
    use_detail_basic = b.emit_res(OP_LOGICAL_AND, b.t_bool, b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, mp_y, c_f05), not_special_detail)
    use_detail = b.emit_res(OP_LOGICAL_OR, b.t_bool, use_detail_basic, is_detail_sub)
    use_detail_add = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, mp_y, c_f15)
    use_detail_mul2x = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, mp_y, c_f25)
    use_detail3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, use_detail, use_detail, use_detail)
    use_detail_add3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, use_detail_add, use_detail_add, use_detail_add)
    use_detail_mul2x3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, use_detail_mul2x, use_detail_mul2x, use_detail_mul2x)
    is_detail_sub3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_detail_sub, is_detail_sub, is_detail_sub)
    is_detail_sub_cur_tex3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_detail_sub_cur_tex, is_detail_sub_cur_tex, is_detail_sub_cur_tex)
    detail_add_or_mul = b.emit_res(OP_SELECT, b.t_vec3, use_detail_add3, albedo_p_detail, albedo_x_detail)
    detail_mul2x_or_add = b.emit_res(OP_SELECT, b.t_vec3, use_detail_mul2x3, albedo_x_detail_2x, detail_add_or_mul)
    detail_sub_rgb = b.emit_res(OP_SELECT, b.t_vec3, is_detail_sub_cur_tex3, albedo_m_detail, detail_m_albedo)
    detail_rgb_combined = b.emit_res(OP_SELECT, b.t_vec3, is_detail_sub3, detail_sub_rgb, detail_mul2x_or_add)
    env_k = b.emit_res(OP_FNEGATE, b.t_f32, mp_y)
    env_k3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec3, env_k, env_k, env_k)
    env_blended = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FMIX, albedo_rgb, detail_rgb, env_k3)
    use_env3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, use_env, use_env, use_env)
    base_no_detail = b.emit_res(OP_SELECT, b.t_vec3, use_env3, env_blended, albedo_rgb)
    base_no_detail_or_si_mul = b.emit_res(OP_SELECT, b.t_vec3, use_detail_mul_si3, albedo_x_detail, base_no_detail)
    base_rgb_untinted = b.emit_res(OP_SELECT, b.t_vec3, use_detail3, detail_rgb_combined, base_no_detail_or_si_mul)
    base_rgb_tinted = b.emit_res(OP_FMUL, b.t_vec3, base_rgb_untinted, tint_rgb)
    skip_base_tint = b.emit_res(OP_LOGICAL_OR, b.t_bool, is_post_mul_add, is_alpha_si_tfactor)
    skip_base_tint3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, skip_base_tint, skip_base_tint, skip_base_tint)
    base_rgb = b.emit_res(OP_SELECT, b.t_vec3, skip_base_tint3, base_rgb_untinted, base_rgb_tinted)

    # Load dyn_light_meta early (x=count, y=disableDefaultSun)
    # SRC: ChromeEngine2.c:39574-39582 (FUN_1003b580: DefaultLight disabled when color <= 0)
    p_lmeta = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i8)
    lmeta = b.emit_res(OP_LOAD, b.t_vec4, p_lmeta)
    lcount_f = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, lmeta, 0)
    lcount_i = b.emit_res(OP_CONVERT_F_TO_S, b.t_i32, lcount_f)
    sun_off_f = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, lmeta, 1)
    sun_off = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, sun_off_f, c_f05)
    sun_off3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, sun_off, sun_off, sun_off)

    # Sun fallback
    p_sun = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i5)
    sun4 = b.emit_res(OP_LOAD, b.t_vec4, p_sun)
    sun_xyz = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, sun4, sun4, 0, 1, 2)
    sun_amb = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, sun4, 3)
    sun_n = b.safe_normalize_vec3(sun_xyz, c_up, c_eps)
    dot_sn = b.emit_res(OP_DOT, b.t_f32, wn, sun_n)
    ndotl = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, dot_sn, c_f0)
    one_minus_amb = b.emit_res(OP_FSUB, b.t_f32, c_f1, sun_amb)
    diff_term = b.emit_res(OP_FMUL, b.t_f32, one_minus_amb, ndotl)
    sun_factor = b.emit_res(OP_FADD, b.t_f32, sun_amb, diff_term)
    sun_lit_raw = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, base_rgb, sun_factor)
    sun_lit = b.emit_res(OP_SELECT, b.t_vec3, sun_off3, c_zero3, sun_lit_raw)

    # Lightmap / Sky selection
    # When global dynamic sun shadows are enabled (sh_en), de-light baked shadows:
    # - Terrain: CH_C (2048x2048) has sharp CH_S shadow (~0.44) baked in while CH_S (512x512) has blurred edges.
    #   Divide out baked shadow via mix(0.44, 1.0, smoothstep(0.52, 0.78, lmap_lum)) to avoid inner dark rims & outer halos.
    #   SRC: ChromeEngine2.c:35107-35115 (FUN_10031700), 35397-35398 (FUN_10031db0), Data/Materials/terrain/terrain.mat:6-36
    # - Buildings/props: albedo is clean; soften baked lightmap so dynamic sun/shadows dominate while preserving subtle indoor AO and AlphaSi glow
    p_sh_par = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i13)
    sh_par = b.emit_res(OP_LOAD, b.t_vec4, p_sh_par)
    sh_str = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, sh_par, 0)
    sh_inv = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, sh_par, 1)
    sh_nbias = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, sh_par, 2)
    sh_en_f = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, sh_par, 3)
    sh_en = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, sh_en_f, c_f05)
    sh_en3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, sh_en, sh_en, sh_en)

    # Alpha-masked self-illumination pixel shaders:
    # - AlphaSiNoise (4.0): lmap + detail.rgb * albedo.a (Sterowka.psh, Tex_Lightmap_AlphaSINoise.psh)
    # - AlphaSi (5.0): lmap + tint.rgb * albedo.a (LightmapMask.psh, Tex2_Lightmap_AlphaSI.psh, Tex_Lightmap_AlphaSISin.psh)
    # - AlphaSiBx2Noise (7.0): lmap + vec3(detail.b * saturate((albedo.a - 0.5) * 2.0)) (Tex_Lightmap_AlphaEnv&SI.psh)
    # - AlphaSiBx2 (8.0): lmap + tint.rgb * saturate((albedo.a - 0.5) * 2.0) (Tex_Lightmap_AlphaEnv&SISin.psh, AlphaEnv.psh)
    # SRC: Data/materials/Templates/Sterowka.psh:25-33, Tex_Lightmap_AlphaSINoise.psh:9-13, LightmapMask.psh:15-17,
    #      Tex_Lightmap_AlphaSISin.psh:6-9, Tex_Lightmap_AlphaEnv&SI.psh:10-16, Tex_Lightmap_AlphaEnv&SISin.psh:9-15
    albedo_a_bx2_raw = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FSUB, b.t_f32, albedo_a, c_f05), c_f2)
    albedo_a_bx2 = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, albedo_a_bx2_raw, c_f0, c_f1)
    si_alpha = b.emit_res(OP_SELECT, b.t_f32, is_alpha_si_bx2, albedo_a_bx2, albedo_a)
    si_noise_rgb = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, detail_rgb, si_alpha)
    detail_b = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, detail_rgb, 2)
    si_bx2_noise_s = b.emit_res(OP_FMUL, b.t_f32, detail_b, si_alpha)
    si_bx2_noise_rgb = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec3, si_bx2_noise_s, si_bx2_noise_s, si_bx2_noise_s)
    is_alpha_si_bx2_noise3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_alpha_si_bx2_noise, is_alpha_si_bx2_noise, is_alpha_si_bx2_noise)
    si_noise_eff_rgb = b.emit_res(OP_SELECT, b.t_vec3, is_alpha_si_bx2_noise3, si_bx2_noise_rgb, si_noise_rgb)
    si_tfactor_rgb = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, tint_rgb, si_alpha)
    is_alpha_si_tfactor3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_alpha_si_tfactor, is_alpha_si_tfactor, is_alpha_si_tfactor)
    si_mask_rgb = b.emit_res(OP_SELECT, b.t_vec3, is_alpha_si_tfactor3, si_tfactor_rgb, si_noise_eff_rgb)
    lmap_plus_si = b.emit_res(OP_FADD, b.t_vec3, lmap_rgb, si_mask_rgb)
    is_alpha_si3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_alpha_si, is_alpha_si, is_alpha_si)
    lmap_rgb_eff = b.emit_res(OP_SELECT, b.t_vec3, is_alpha_si3, lmap_plus_si, lmap_rgb)

    lmap_lit_orig = b.emit_res(OP_FMUL, b.t_vec3, base_rgb, lmap_rgb_eff)
    cond_terr3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, cond_terr, cond_terr, cond_terr)

    # Terrain de-light: CH_C (2048x2048) has sharp baked shadow (~0.44 ambient floor),
    # while CH_S (512x512, blurred per FUN_10031700) has soft edges spanning [0.52 .. 0.78].
    # Using mix(0.44, 1.0, smoothstep(0.52, 0.78, lmap_lum)) removes both dark inner rims and bright outer halos.
    # SRC: ChromeEngine2.c:35107-35115 (FUN_10031700: 5-tap 0.2 blur on terrain map),
    #      ChromeEngine2.c:35397-35398 (FUN_10031db0: terrain binds only color_tex + detail_tex),
    #      Data/Materials/terrain/terrain.mat:6-36
    c_third = b.const_f32(1.0 / 3.0)
    c_third3 = b.const_composite(b.t_vec3, [c_third, c_third, c_third])
    c_delit_floor = b.const_f32(0.44)
    c_delit_e0 = b.const_f32(0.52)
    c_delit_e1 = b.const_f32(0.78)
    c_one3 = b.const_composite(b.t_vec3, [c_f1, c_f1, c_f1])
    lmap_lum = b.emit_res(OP_DOT, b.t_f32, lmap_rgb, c_third3)
    lmap_lum_c = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, lmap_lum, c_f0, c_f1)
    terr_s_t = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_SMOOTHSTEP, c_delit_e0, c_delit_e1, lmap_lum_c)
    terr_s_eff = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMIX, c_delit_floor, c_f1, terr_s_t)
    terr_inv_s = b.emit_res(OP_FDIV, b.t_f32, c_f1, terr_s_eff)
    terr_delit_raw = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, base_rgb, terr_inv_s)
    terr_delit = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FMIN, terr_delit_raw, c_one3)

    # Building/prop lighting in Dynamic mode (Etap 10.1):
    # Preserve 100% of baked lmap_rgb (ceiling/floor lamp pools and indoor radiosity from lmaps.zip) so interior
    # rooms keep all baked lamp illumination; AlphaSi* self-illumination is added AFTER sun_mod so glowing lamps/screens
    # are never darkened by sun shadows.
    bldg_delit = b.emit_res(OP_FMUL, b.t_vec3, base_rgb, lmap_rgb)

    delit_lm_rgb = b.emit_res(OP_SELECT, b.t_vec3, cond_terr3, terr_delit, bldg_delit)
    lmap_lit = b.emit_res(OP_SELECT, b.t_vec3, sh_en3, delit_lm_rgb, lmap_lit_orig)

    use_lm = b.emit_res(OP_LOGICAL_OR, b.t_bool, cond_lm, cond_terr)
    use_lm3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, use_lm, use_lm, use_lm)
    lit_base_rgb = b.emit_res(OP_SELECT, b.t_vec3, use_lm3, lmap_lit, sun_lit)

    # Dynamic lights additive diffuse + Etap 10.1 Blinn-Phong specular contribution (up to 32 lights in UBO)
    # SRC: ChromeEngine2.c:39145-39390, 59360-59370, 284643-284735 (CLight), Data/materials/Templates/SpecularMask.psh:14
    view_to_cam = b.emit_res(OP_FNEGATE, b.t_vec3, view_dir)
    spec_mask_val = b.emit_res(OP_SELECT, b.t_f32, has_spec_mask, albedo_a, c_f1)
    spec_eff_raw = b.emit_res(OP_FMUL, b.t_f32, spec_strength, spec_mask_val)
    spec_eff = b.emit_res(OP_SELECT, b.t_f32, sh_en, spec_eff_raw, c_f0)
    c_spec_eps = b.const_f32(1e-4)
    c_spec_edge = b.const_f32(0.1)

    # TODO(RE): analytical spot cone fallback (RE-032 §6: spotmap texture projection)
    c_cos_outer = b.const_f32(0.76604444)  # cos(40 deg)
    c_cos_range = b.const_f32(0.17364818)  # cos(20 deg) - cos(40 deg)
    # Etap 10.4 local Omni/Spot shadow atlas constants (3072x2048 = 6x4 tiles of 512x512)
    c_lsh_att_eps = b.const_f32(1e-4)
    c_lsh_w_eps = b.const_f32(1e-3)
    c_lsh_inv6 = b.const_f32(1.0 / 6.0)
    c_lsh_inv4 = b.const_f32(1.0 / 4.0)
    c_lsh_du = b.const_f32(1.0 / 3072.0)
    c_lsh_dv = b.const_f32(1.0 / 2048.0)
    c_lsh_margin_lo = b.const_f32(1.5 / 512.0)
    c_lsh_margin_hi = b.const_f32(1.0 - 1.5 / 512.0)
    c_lsh_zbias = b.const_f32(0.0005)
    c_lsh_inv5 = b.const_f32(0.2)
    # Live Graphics Studio params (ubo.fx_params[1..3])
    fx1_3d = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i17, b.c_i1))
    fx2_3d = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i17, b.c_i2))
    fx3_3d = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i17, b.c_i3))
    fx_em_boost = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx1_3d, 1)
    fx_spec_scale = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx1_3d, 2)
    c_lsh_floor = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx1_3d, 3)
    fx_bldg_floor = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx2_3d, 0)
    fx_dbg_view = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx3_3d, 0)
    fx_csm_en_f = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx3_3d, 3)
    fx_csm_en = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, fx_csm_en_f, c_f05)
    c_f3 = b.const_f32(3.0)
    c_f4 = b.const_f32(4.0)
    c_f5 = b.const_f32(5.0)
    c_f025 = b.const_f32(0.25)
    c_spot_unlock = b.const_f32(0.75)
    c_omni_unlock_base = b.const_f32(0.14)
    c_omni_lmap_damp = b.const_f32(0.75)
    c_spec_unlock_k = b.const_f32(0.55)

    entry_lbl_dyn = b.alloc()
    loop_hdr = b.alloc()
    loop_body = b.alloc()
    loop_cont = b.alloc()
    loop_merge = b.alloc()

    b.emit(OP_BRANCH, entry_lbl_dyn)
    b.emit(OP_LABEL, entry_lbl_dyn)
    b.emit(OP_BRANCH, loop_hdr)

    b.emit(OP_LABEL, loop_hdr)
    phi_i = b.alloc()
    phi_acc = b.alloc()
    phi_spec = b.alloc()
    i_next_id = b.alloc()
    acc_next_id = b.alloc()
    spec_next_id = b.alloc()
    b.body.append(b.inst(OP_PHI, b.t_i32, phi_i, b.c_i0, entry_lbl_dyn, i_next_id, loop_cont))
    b.body.append(b.inst(OP_PHI, b.t_vec3, phi_acc, c_zero3, entry_lbl_dyn, acc_next_id, loop_cont))
    b.body.append(b.inst(OP_PHI, b.t_vec3, phi_spec, c_zero3, entry_lbl_dyn, spec_next_id, loop_cont))
    b.emit(OP_LOOP_MERGE, loop_merge, loop_cont, 0)
    cond_loop = b.emit_res(OP_SLESS_THAN, b.t_bool, phi_i, lcount_i)
    b.emit(OP_BRANCH_CONDITIONAL, cond_loop, loop_body, loop_merge)

    b.emit(OP_LABEL, loop_body)
    p_lpr = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i9, phi_i)
    lpr = b.emit_res(OP_LOAD, b.t_vec4, p_lpr)
    p_lct = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i10, phi_i)
    lct = b.emit_res(OP_LOAD, b.t_vec4, p_lct)
    p_ldm = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i11, phi_i)
    ldm = b.emit_res(OP_LOAD, b.t_vec4, p_ldm)
    p_lex = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i14, phi_i)
    lex = b.emit_res(OP_LOAD, b.t_vec4, p_lex)

    l_pos = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, lpr, lpr, 0, 1, 2)
    l_range = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, lpr, 3)
    l_col = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, lct, lct, 0, 1, 2)
    l_type = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, lct, 3)
    l_sdir = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, ldm, ldm, 0, 1, 2)
    l_min_d = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, ldm, 3)
    l_atten_k = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, lex, 0)
    l_sh_slot_p1 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, lex, 1)
    l_sh_near = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, lex, 2)
    l_sh_bias = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, lex, 3)

    is_dir_l = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, l_type, c_f05)
    is_spot_l = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, l_type, c_f25)

    # Point/Spot vector to light
    to_l = b.emit_res(OP_FSUB, b.t_vec3, l_pos, wp)
    dist_l = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_LENGTH, to_l)
    l_dir_pt = b.safe_normalize_vec3(to_l, c_up, c_eps)
    l_dir_neg = b.emit_res(OP_FNEGATE, b.t_vec3, l_pos)
    l_dir_sun = b.safe_normalize_vec3(l_dir_neg, c_up, c_eps)
    is_dir3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_dir_l, is_dir_l, is_dir_l)
    l_dir = b.emit_res(OP_SELECT, b.t_vec3, is_dir3, l_dir_sun, l_dir_pt)

    # Distance attenuation:
    # - Static mode (DX8 1:1): clamp(1 - (dist - minD) / max(range - minD, 1.0), 0, 1)^2
    # - Dynamic mode (Etap 10.1): physically consistent windowed inverse-square using CLight::attenuationAtMax (+0x214):
    #   u = clamp((dist - minD) / max(range - minD, 1.0), 0, 1); att = (1 - u^2)^2 / (1 + attenK * u^2)
    # SRC: ChromeEngine2.c:284651-284655 (FUN_102160e0 CLight minDist/maxDist/attenuationAtMax)
    denom = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_FSUB, b.t_f32, l_range, l_min_d), c_f1)
    u_raw = b.emit_res(OP_FDIV, b.t_f32, b.emit_res(OP_FSUB, b.t_f32, dist_l, l_min_d), denom)
    att_lin = b.emit_res(OP_FSUB, b.t_f32, c_f1, u_raw)
    att_c = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, att_lin, c_f0, c_f1)
    att_sq = b.emit_res(OP_FMUL, b.t_f32, att_c, att_c)
    u_clamped = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, u_raw, c_f0, c_f1)
    u_sq = b.emit_res(OP_FMUL, b.t_f32, u_clamped, u_clamped)
    win = b.emit_res(OP_FSUB, b.t_f32, c_f1, u_sq)
    win_sq = b.emit_res(OP_FMUL, b.t_f32, win, win)
    inv_sq_den = b.emit_res(OP_FADD, b.t_f32, c_f1, b.emit_res(OP_FMUL, b.t_f32, l_atten_k, u_sq))
    att_dyn = b.emit_res(OP_FDIV, b.t_f32, win_sq, inv_sq_den)
    att_pt = b.emit_res(OP_SELECT, b.t_f32, sh_en, att_dyn, att_sq)
    att_base = b.emit_res(OP_SELECT, b.t_f32, is_dir_l, c_f1, att_pt)

    # Spot cone factor
    sdir_n = b.safe_normalize_vec3(l_sdir, c_fwd, c_eps)
    neg_l_dir = b.emit_res(OP_FNEGATE, b.t_vec3, l_dir_pt)
    cos_a = b.emit_res(OP_DOT, b.t_f32, neg_l_dir, sdir_n)
    spot_raw = b.emit_res(OP_FDIV, b.t_f32, b.emit_res(OP_FSUB, b.t_f32, cos_a, c_cos_outer), c_cos_range)
    spot_fac = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, spot_raw, c_f0, c_f1)
    att_spot = b.emit_res(OP_FMUL, b.t_f32, att_base, spot_fac)
    att_final = b.emit_res(OP_SELECT, b.t_f32, is_spot_l, att_spot, att_base)

    # Exact DX8 material light-type acceptance bitmask ((mat+0x154) >> 16): (mat_light_mask & (1 << l_type)) != 0
    # Etap 10.1: in Dynamic mode (sh_en), unlock Omni/Omni2/Spot (!is_dir_l) on lightmapped architecture/terrain (use_lm),
    # while scaling unlocked Omni fill lights down on already-baked lightmapped walls so indoor scenes are not
    # double-lit on top of lmaps.zip, whereas unlocked Spot lights (flashlight) stay vivid.
    # SRC: ChromeEngine2.c:293306-293409 (Light(...) |= 1<<(t+16)), 294309 (Lighting() |= 0x70000), 39199-39201 (FUN_1003af90)
    l_type_i = b.emit_res(OP_CONVERT_F_TO_S, b.t_i32, b.emit_res(OP_FADD, b.t_f32, l_type, c_f05))
    l_bit_i = b.emit_res(OP_SHIFT_LEFT_LOGICAL, b.t_i32, b.c_i1, l_type_i)
    l_allowed = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, mat_light_mask_i, l_bit_i), b.c_i0)
    not_dir_l = b.emit_res(OP_LOGICAL_NOT, b.t_bool, is_dir_l)
    dyn_lm_unlock = b.emit_res(OP_LOGICAL_AND, b.t_bool, sh_en, b.emit_res(OP_LOGICAL_AND, b.t_bool, use_lm, not_dir_l))
    omni_unlock_scale = b.emit_res(OP_FMUL, b.t_f32, c_omni_unlock_base,
                                   b.emit_res(OP_FSUB, b.t_f32, c_f1, b.emit_res(OP_FMUL, b.t_f32, c_omni_lmap_damp, lmap_lum_c)))
    unlock_diff_scale = b.emit_res(OP_SELECT, b.t_f32, is_spot_l, c_spot_unlock, omni_unlock_scale)
    diff_allow_scale = b.emit_res(OP_SELECT, b.t_f32, l_allowed, c_f1, b.emit_res(OP_SELECT, b.t_f32, dyn_lm_unlock, unlock_diff_scale, c_f0))
    spec_allow_scale = b.emit_res(OP_SELECT, b.t_f32, l_allowed, c_f1, b.emit_res(OP_SELECT, b.t_f32, dyn_lm_unlock, c_spec_unlock_k, c_f0))
    att_masked = b.emit_res(OP_FMUL, b.t_f32, att_final, diff_allow_scale)
    att_spec_masked = b.emit_res(OP_FMUL, b.t_f32, att_final, spec_allow_scale)

    # Etap 10.4: Local Omni/Spot shadow map evaluation (5-tap PCF on 6x4 atlas, skipped when unshadowed or attenuated out)
    # SRC: ChromeEngine2.c:311579-311775 (FUN_10238020/FUN_10238280 CShadowMapMgr), 320726-320890 (FUN_10242670 CLight frustum)
    has_lsh_slot = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, l_sh_slot_p1, c_f05)
    has_lsh_att = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, att_final, c_lsh_att_eps)
    do_local_sh = b.emit_res(OP_LOGICAL_AND, b.t_bool, sh_en, b.emit_res(OP_LOGICAL_AND, b.t_bool, has_lsh_slot, has_lsh_att))
    lsh_then_lbl = b.alloc()
    lsh_merge_lbl = b.alloc()
    b.emit(OP_SELECTION_MERGE, lsh_merge_lbl, 0)
    b.emit(OP_BRANCH_CONDITIONAL, do_local_sh, lsh_then_lbl, lsh_merge_lbl)

    b.emit(OP_LABEL, lsh_then_lbl)
    slot_i_sub = b.emit_res(OP_ISUB, b.t_i32, b.emit_res(OP_CONVERT_F_TO_S, b.t_i32, b.emit_res(OP_FADD, b.t_f32, l_sh_slot_p1, c_f05)), b.c_i1)
    slot_i_lo = b.emit_res(OP_SELECT, b.t_i32, b.emit_res(OP_SLESS_THAN, b.t_bool, slot_i_sub, b.c_i0), b.c_i0, slot_i_sub)
    slot_i = b.emit_res(OP_SELECT, b.t_i32, b.emit_res(OP_SLESS_THAN, b.t_bool, b.c_i3, slot_i_lo), b.c_i3, slot_i_lo)
    slot_f = b.emit_res(OP_CONVERT_S_TO_F, b.t_f32, slot_i)

    # Bias receiver slightly along surface normal + toward light in linear world cm
    wp_lb1 = b.emit_res(OP_FADD, b.t_vec3, wp, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, wn, l_sh_bias))
    wp_lb = b.emit_res(OP_FADD, b.t_vec3, wp_lb1, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, l_dir_pt, b.emit_res(OP_FMUL, b.t_f32, l_sh_bias, c_f05)))

    # Spot projection from ubo.shadow_vp[4 + slot_i * 6]
    spot_mat_idx = b.emit_res(OP_IADD, b.t_i32, b.c_i4, b.emit_res(OP_IMUL, b.t_i32, slot_i, b.c_i6))
    p_spot_vp = b.emit_res(OP_ACCESS_CHAIN, ptr_u_mat4, var_ubo, b.c_i12, spot_mat_idx)
    m_spot_vp = b.emit_res(OP_LOAD, b.t_mat4, p_spot_vp)
    wp_lb4 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, wp_lb, c_f1)
    sp_clip = b.emit_res(OP_MATRIX_TIMES_VECTOR, b.t_vec4, m_spot_vp, wp_lb4)
    sp_cx = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, sp_clip, 0)
    sp_cy = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, sp_clip, 1)
    sp_cz = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, sp_clip, 2)
    sp_cw = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, sp_clip, 3)
    sp_cw_safe = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, sp_cw, c_lsh_att_eps)
    sp_u = b.emit_res(OP_FADD, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FDIV, b.t_f32, sp_cx, sp_cw_safe), c_f05), c_f05)
    sp_v = b.emit_res(OP_FADD, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FDIV, b.t_f32, sp_cy, sp_cw_safe), c_f05), c_f05)
    sp_z = b.emit_res(OP_FDIV, b.t_f32, sp_cz, sp_cw_safe)
    sp_in_u = b.emit_res(OP_LOGICAL_AND, b.t_bool, b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, sp_u, c_f0), b.emit_res(OP_FORD_LESS_THAN, b.t_bool, sp_u, c_f1))
    sp_in_v = b.emit_res(OP_LOGICAL_AND, b.t_bool, b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, sp_v, c_f0), b.emit_res(OP_FORD_LESS_THAN, b.t_bool, sp_v, c_f1))
    sp_in_z = b.emit_res(OP_LOGICAL_AND, b.t_bool, b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, sp_z, c_f0), b.emit_res(OP_FORD_LESS_THAN, b.t_bool, sp_z, c_f1))
    sp_valid = b.emit_res(OP_LOGICAL_AND, b.t_bool, b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, sp_cw, c_lsh_w_eps),
                          b.emit_res(OP_LOGICAL_AND, b.t_bool, sp_in_u, b.emit_res(OP_LOGICAL_AND, b.t_bool, sp_in_v, sp_in_z)))

    # Analytical 6-face Omni cube-atlas projection matching RH_ZO cube face matrices (+X,-X,+Y,-Y,+Z,-Z)
    om_d = b.emit_res(OP_FSUB, b.t_vec3, wp_lb, l_pos)
    om_dx = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, om_d, 0)
    om_dy = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, om_d, 1)
    om_dz = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, om_d, 2)
    om_ax = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FABS, om_dx)
    om_ay = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FABS, om_dy)
    om_az = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FABS, om_dz)
    om_ndx = b.emit_res(OP_FNEGATE, b.t_f32, om_dx)
    om_ndy = b.emit_res(OP_FNEGATE, b.t_f32, om_dy)
    om_ndz = b.emit_res(OP_FNEGATE, b.t_f32, om_dz)

    dom_x = b.emit_res(OP_LOGICAL_AND, b.t_bool,
                       b.emit_res(OP_FORD_GREATER_THAN_EQUAL, b.t_bool, om_ax, om_ay),
                       b.emit_res(OP_FORD_GREATER_THAN_EQUAL, b.t_bool, om_ax, om_az))
    dom_y = b.emit_res(OP_LOGICAL_AND, b.t_bool,
                       b.emit_res(OP_LOGICAL_NOT, b.t_bool, dom_x),
                       b.emit_res(OP_FORD_GREATER_THAN_EQUAL, b.t_bool, om_ay, om_az))
    dx_pos = b.emit_res(OP_FORD_GREATER_THAN_EQUAL, b.t_bool, om_dx, c_f0)
    dy_pos = b.emit_res(OP_FORD_GREATER_THAN_EQUAL, b.t_bool, om_dy, c_f0)
    dz_pos = b.emit_res(OP_FORD_GREATER_THAN_EQUAL, b.t_bool, om_dz, c_f0)

    # Face 0(+X): sc=+dz, tc=-dy | Face 1(-X): sc=-dz, tc=-dy
    fx_face = b.emit_res(OP_SELECT, b.t_f32, dx_pos, c_f0, c_f1)
    fx_sc = b.emit_res(OP_SELECT, b.t_f32, dx_pos, om_dz, om_ndz)
    fx_tc = om_ndy
    # Face 2(+Y): sc=+dx, tc=-dz | Face 3(-Y): sc=+dx, tc=+dz
    fy_face = b.emit_res(OP_SELECT, b.t_f32, dy_pos, c_f2, c_f3)
    fy_sc = om_dx
    fy_tc = b.emit_res(OP_SELECT, b.t_f32, dy_pos, om_ndz, om_dz)
    # Face 4(+Z): sc=-dx, tc=-dy | Face 5(-Z): sc=+dx, tc=-dy
    fz_face = b.emit_res(OP_SELECT, b.t_f32, dz_pos, c_f4, c_f5)
    fz_sc = b.emit_res(OP_SELECT, b.t_f32, dz_pos, om_ndx, om_dx)
    fz_tc = om_ndy

    om_face_yz = b.emit_res(OP_SELECT, b.t_f32, dom_y, fy_face, fz_face)
    om_face = b.emit_res(OP_SELECT, b.t_f32, dom_x, fx_face, om_face_yz)
    om_sc_yz = b.emit_res(OP_SELECT, b.t_f32, dom_y, fy_sc, fz_sc)
    om_sc = b.emit_res(OP_SELECT, b.t_f32, dom_x, fx_sc, om_sc_yz)
    om_tc_yz = b.emit_res(OP_SELECT, b.t_f32, dom_y, fy_tc, fz_tc)
    om_tc = b.emit_res(OP_SELECT, b.t_f32, dom_x, fx_tc, om_tc_yz)
    om_ma_yz = b.emit_res(OP_SELECT, b.t_f32, dom_y, om_ay, om_az)
    om_ma = b.emit_res(OP_SELECT, b.t_f32, dom_x, om_ax, om_ma_yz)

    om_ma_safe = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, om_ma, c_lsh_w_eps)
    om_u = b.emit_res(OP_FADD, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FDIV, b.t_f32, om_sc, om_ma_safe), c_f05), c_f05)
    om_v = b.emit_res(OP_FADD, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FDIV, b.t_f32, om_tc, om_ma_safe), c_f05), c_f05)
    om_far = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, l_range, b.emit_res(OP_FADD, b.t_f32, l_sh_near, c_f1))
    om_z_scale = b.emit_res(OP_FDIV, b.t_f32, om_far, b.emit_res(OP_FSUB, b.t_f32, om_far, l_sh_near))
    om_z = b.emit_res(OP_FMUL, b.t_f32, om_z_scale, b.emit_res(OP_FSUB, b.t_f32, c_f1, b.emit_res(OP_FDIV, b.t_f32, l_sh_near, om_ma_safe)))
    om_valid = b.emit_res(OP_LOGICAL_AND, b.t_bool,
                          b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, om_ma, l_sh_near),
                          b.emit_res(OP_FORD_LESS_THAN, b.t_bool, om_ma, om_far))

    loc_face_f = b.emit_res(OP_SELECT, b.t_f32, is_spot_l, c_f0, om_face)
    loc_u_raw = b.emit_res(OP_SELECT, b.t_f32, is_spot_l, sp_u, om_u)
    loc_v_raw = b.emit_res(OP_SELECT, b.t_f32, is_spot_l, sp_v, om_v)
    loc_z = b.emit_res(OP_SELECT, b.t_f32, is_spot_l, sp_z, om_z)
    loc_valid = b.emit_res(OP_SELECT, b.t_bool, is_spot_l, sp_valid, om_valid)

    loc_u_c = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, loc_u_raw, c_lsh_margin_lo, c_lsh_margin_hi)
    loc_v_c = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, loc_v_raw, c_lsh_margin_lo, c_lsh_margin_hi)
    loc_atl_u = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FADD, b.t_f32, loc_face_f, loc_u_c), c_lsh_inv6)
    loc_atl_v = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FADD, b.t_f32, slot_f, loc_v_c), c_lsh_inv4)
    loc_z_cmp = b.emit_res(OP_FSUB, b.t_f32, loc_z, c_lsh_zbias)

    lsh_samp = b.emit_res(OP_LOAD, t_samp_img, s_local_shadow)
    lsh_pcf_sum = c_f0
    for dxi, dyi in ((0, 0), (-1, -1), (1, -1), (-1, 1), (1, 1)):
        tu = loc_atl_u if dxi == 0 else (b.emit_res(OP_FSUB, b.t_f32, loc_atl_u, c_lsh_du) if dxi < 0 else b.emit_res(OP_FADD, b.t_f32, loc_atl_u, c_lsh_du))
        tv = loc_atl_v if dyi == 0 else (b.emit_res(OP_FSUB, b.t_f32, loc_atl_v, c_lsh_dv) if dyi < 0 else b.emit_res(OP_FADD, b.t_f32, loc_atl_v, c_lsh_dv))
        tuv = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec2, tu, tv)
        ttex = b.emit_res(OP_IMAGE_SAMPLE_EXPLICIT_LOD, b.t_vec4, lsh_samp, tuv, 0x2, c_f0)
        tdep = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, ttex, 0)
        tlit = b.emit_res(OP_FORD_LESS_THAN_EQUAL, b.t_bool, loc_z_cmp, tdep)
        lsh_pcf_sum = b.emit_res(OP_FADD, b.t_f32, lsh_pcf_sum, b.emit_res(OP_SELECT, b.t_f32, tlit, c_f1, c_f0))
    lsh_pcf = b.emit_res(OP_FMUL, b.t_f32, lsh_pcf_sum, c_lsh_inv5)
    lsh_vis_diff_raw = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMIX, c_lsh_floor, c_f1, lsh_pcf)
    lsh_vis_diff_then = b.emit_res(OP_SELECT, b.t_f32, loc_valid, lsh_vis_diff_raw, c_f1)
    lsh_vis_spec_then = b.emit_res(OP_SELECT, b.t_f32, loc_valid, lsh_pcf, c_f1)
    b.emit(OP_BRANCH, lsh_merge_lbl)

    b.emit(OP_LABEL, lsh_merge_lbl)
    lsh_vis_diff = b.emit_res(OP_PHI, b.t_f32, c_f1, loop_body, lsh_vis_diff_then, lsh_then_lbl)
    lsh_vis_spec = b.emit_res(OP_PHI, b.t_f32, c_f1, loop_body, lsh_vis_spec_then, lsh_then_lbl)

    # Diffuse N.L + DX8 per-light Ambient (0.25 on Lighting() non-lightmapped meshes) * att * localShadowVis * color
    # SRC: ChromeEngine2.c:322820-322833 (FUN_10245d50 SetLights: D3DLIGHT8 Ambient = Diffuse = light.color),
    #      Data/materials/Templates/@SpecularMask.mtt:31, @Standard.mtt:30 (AmbientColor(0.25, 0.25, 0.25, 1.0))
    ndotl_d = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_DOT, b.t_f32, wn, l_dir), c_f0)
    l_amb = b.emit_res(OP_SELECT, b.t_f32, use_lm, c_f0, c_f025)
    l_term = b.emit_res(OP_FADD, b.t_f32, ndotl_d, l_amb)
    l_weight = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, l_term, att_masked), lsh_vis_diff)
    l_contrib = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, l_col, l_weight)
    b.body.append(b.inst(OP_FADD, b.t_vec3, acc_next_id, phi_acc, l_contrib))

    # Blinn-Phong specular per dynamic light (Etap 10.1 + 10.4 local shadow mask, gated by spec_eff == 0 in Static mode)
    h_raw = b.emit_res(OP_FADD, b.t_vec3, l_dir, view_to_cam)
    h_vec = b.safe_normalize_vec3(h_raw, c_up, c_eps)
    ndoth_raw = b.emit_res(OP_DOT, b.t_f32, wn, h_vec)
    ndoth = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, ndoth_raw, c_spec_eps)
    spec_p = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_POW, ndoth, spec_pow)
    spec_gate = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_SMOOTHSTEP, c_f0, c_spec_edge, ndotl_d)
    spec_w = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, spec_p, spec_gate), att_spec_masked), lsh_vis_spec)
    l_spec_contrib = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, l_col, spec_w)
    b.body.append(b.inst(OP_FADD, b.t_vec3, spec_next_id, phi_spec, l_spec_contrib))
    b.emit(OP_BRANCH, loop_cont)

    b.emit(OP_LABEL, loop_cont)
    b.body.append(b.inst(OP_IADD, b.t_i32, i_next_id, phi_i, b.c_i1))
    b.emit(OP_BRANCH, loop_hdr)

    b.emit(OP_LABEL, loop_merge)
    dyn_lit = b.emit_res(OP_FMUL, b.t_vec3, base_rgb, phi_acc)
    lit_rgb_pre_shadow = b.emit_res(OP_FADD, b.t_vec3, lit_base_rgb, dyn_lit)

    # Etap 10.4: 4-Cascade Sun CSM (2048x2048 = 2x2 atlas of 1024x1024 tiles) + 3x3 PCF
    p_view = b.emit_res(OP_ACCESS_CHAIN, ptr_u_mat4, var_ubo, b.c_i0)
    m_view = b.emit_res(OP_LOAD, b.t_mat4, p_view)
    wp4_v = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, wp, c_f1)
    vpos4 = b.emit_res(OP_MATRIX_TIMES_VECTOR, b.t_vec4, m_view, wp4_v)
    view_z = b.emit_res(OP_FNEGATE, b.t_f32, b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, vpos4, 2))

    p_csplits = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i15)
    csplits = b.emit_res(OP_LOAD, b.t_vec4, p_csplits)
    sp_c0 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, csplits, 0)
    sp_c1 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, csplits, 1)
    sp_c2 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, csplits, 2)
    sp_c3 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, csplits, 3)

    p_cbias = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i16)
    cbias = b.emit_res(OP_LOAD, b.t_vec4, p_cbias)
    bs_c0 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, cbias, 0)
    bs_c1 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, cbias, 1)
    bs_c2 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, cbias, 2)
    bs_c3 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, cbias, 3)

    in_c0 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, view_z, sp_c0)
    in_c1 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, view_z, sp_c1)
    in_c2 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, view_z, sp_c2)
    casc_23 = b.emit_res(OP_SELECT, b.t_i32, in_c2, b.c_i2, b.c_i3)
    casc_123 = b.emit_res(OP_SELECT, b.t_i32, in_c1, b.c_i1, casc_23)
    casc_i = b.emit_res(OP_SELECT, b.t_i32, in_c0, b.c_i0, casc_123)

    bias_23 = b.emit_res(OP_SELECT, b.t_f32, in_c2, bs_c2, bs_c3)
    bias_123 = b.emit_res(OP_SELECT, b.t_f32, in_c1, bs_c1, bias_23)
    casc_bias = b.emit_res(OP_SELECT, b.t_f32, in_c0, bs_c0, bias_123)

    tile_u_23 = b.emit_res(OP_SELECT, b.t_f32, in_c2, c_f0, c_f05)
    tile_u_123 = b.emit_res(OP_SELECT, b.t_f32, in_c1, c_f05, tile_u_23)
    csm_tile_u = b.emit_res(OP_SELECT, b.t_f32, in_c0, c_f0, tile_u_123)
    csm_tile_v = b.emit_res(OP_SELECT, b.t_f32, in_c1, c_f0, c_f05)

    p_sun_vp = b.emit_res(OP_ACCESS_CHAIN, ptr_u_mat4, var_ubo, b.c_i12, casc_i)
    m_sun_vp = b.emit_res(OP_LOAD, b.t_mat4, p_sun_vp)

    sh_off = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, wn, casc_bias)
    wp_biased = b.emit_res(OP_FADD, b.t_vec3, wp, sh_off)
    wp_biased4 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, wp_biased, c_f1)
    l_clip = b.emit_res(OP_MATRIX_TIMES_VECTOR, b.t_vec4, m_sun_vp, wp_biased4)
    l_cx = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, l_clip, 0)
    l_cy = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, l_clip, 1)
    s_z = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, l_clip, 2)
    s_u_local = b.emit_res(OP_FADD, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, l_cx, c_f05), c_f05)
    s_v_local = b.emit_res(OP_FADD, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, l_cy, c_f05), c_f05)

    c_csm_margin_lo = b.const_f32(1.5 / 1024.0)
    c_csm_margin_hi = b.const_f32(1.0 - 1.5 / 1024.0)
    s_u_c = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, s_u_local, c_csm_margin_lo, c_csm_margin_hi)
    s_v_c = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, s_v_local, c_csm_margin_lo, c_csm_margin_hi)
    s_u = b.emit_res(OP_FADD, b.t_f32, csm_tile_u, b.emit_res(OP_FMUL, b.t_f32, s_u_c, c_f05))
    s_v = b.emit_res(OP_FADD, b.t_f32, csm_tile_v, b.emit_res(OP_FMUL, b.t_f32, s_v_c, c_f05))

    c_zbias = b.const_f32(0.0008)
    c_inv9 = b.const_f32(1.0 / 9.0)
    c_fade_k = b.const_f32(12.0)
    c_fade_far_frac = b.const_f32(0.15)
    c_side_k = b.const_f32(4.0)
    c_sh_g = b.const_f32(0.90)
    c_sh_b = b.const_f32(0.74)
    c_sun_r = b.const_f32(0.28)
    c_sun_g = b.const_f32(0.22)
    c_sun_b = b.const_f32(0.08)

    s_z_biased = b.emit_res(OP_FSUB, b.t_f32, s_z, c_zbias)
    sh_samp = b.emit_res(OP_LOAD, t_samp_img, s_shadow)
    pcf_sum = c_f0
    for dy_i in (-1, 0, 1):
        if dy_i == 0:
            tv = s_v
        elif dy_i == -1:
            tv = b.emit_res(OP_FSUB, b.t_f32, s_v, sh_inv)
        else:
            tv = b.emit_res(OP_FADD, b.t_f32, s_v, sh_inv)
        for dx_i in (-1, 0, 1):
            if dx_i == 0:
                tu = s_u
            elif dx_i == -1:
                tu = b.emit_res(OP_FSUB, b.t_f32, s_u, sh_inv)
            else:
                tu = b.emit_res(OP_FADD, b.t_f32, s_u, sh_inv)
            t_uv = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec2, tu, tv)
            t_tex = b.emit_res(OP_IMAGE_SAMPLE_EXPLICIT_LOD, b.t_vec4, sh_samp, t_uv, 0x2, c_f0)
            t_dep = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, t_tex, 0)
            t_lit = b.emit_res(OP_FORD_LESS_THAN_EQUAL, b.t_bool, s_z_biased, t_dep)
            t_val = b.emit_res(OP_SELECT, b.t_f32, t_lit, c_f1, c_f0)
            pcf_sum = b.emit_res(OP_FADD, b.t_f32, pcf_sum, t_val)
    pcf_vis = b.emit_res(OP_FMUL, b.t_f32, pcf_sum, c_inv9)

    # Smooth edge fade near cascade frustum boundary and far distance limit of Cascade 3
    ex = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMIN, s_u_local, b.emit_res(OP_FSUB, b.t_f32, c_f1, s_u_local))
    ey = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMIN, s_v_local, b.emit_res(OP_FSUB, b.t_f32, c_f1, s_v_local))
    edge_d = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMIN, ex, ey)
    fade_xy = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_FMUL, b.t_f32, edge_d, c_fade_k), c_f0, c_f1)
    far_band = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_FMUL, b.t_f32, sp_c3, c_fade_far_frac), c_f1)
    fade_dist = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP,
                           b.emit_res(OP_FDIV, b.t_f32, b.emit_res(OP_FSUB, b.t_f32, sp_c3, view_z), far_band), c_f0, c_f1)
    fade_xy_dist = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMIN, fade_xy, fade_dist)
    in_z = b.emit_res(
        OP_LOGICAL_AND,
        b.t_bool,
        b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, s_z, c_f0),
        b.emit_res(OP_FORD_LESS_THAN, b.t_bool, s_z, c_f1),
    )
    fade = b.emit_res(OP_SELECT, b.t_f32, in_z, fade_xy_dist, c_f0)
    sh_vis_raw = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMIX, c_f1, pcf_vis, fade)
    sh_vis = b.emit_res(OP_SELECT, b.t_f32, fx_csm_en, sh_vis_raw, c_f1)

    sun_side = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_FMUL, b.t_f32, ndotl, c_side_k), c_f0, c_f1)
    sun_vis = b.emit_res(OP_FMUL, b.t_f32, sh_vis, sun_side)
    sun_vis3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec3, sun_vis, sun_vis, sun_vis)

    sh_col_r = b.emit_res(OP_FSUB, b.t_f32, c_f1, sh_str)
    sh_col_g = b.emit_res(OP_FSUB, b.t_f32, c_f1, b.emit_res(OP_FMUL, b.t_f32, sh_str, c_sh_g))
    sh_col_b = b.emit_res(OP_FSUB, b.t_f32, c_f1, b.emit_res(OP_FMUL, b.t_f32, sh_str, c_sh_b))
    sh_col = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec3, sh_col_r, sh_col_g, sh_col_b)

    sun_col_r = b.emit_res(OP_FADD, b.t_f32, c_f1, b.emit_res(OP_FMUL, b.t_f32, sh_str, c_sun_r))
    sun_col_g = b.emit_res(OP_FADD, b.t_f32, c_f1, b.emit_res(OP_FMUL, b.t_f32, sh_str, c_sun_g))
    sun_col_b = b.emit_res(OP_FADD, b.t_f32, c_f1, b.emit_res(OP_FMUL, b.t_f32, sh_str, c_sun_b))
    sun_col = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec3, sun_col_r, sun_col_g, sun_col_b)

    sun_mod = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FMIX, sh_col, sun_col, sun_vis3)
    # Etap 10.1/10.4: Lightmapped buildings (cond_lm && !cond_terr) preserve their baked lmaps.zip ceiling/floor lamp pools,
    # using configurable bldgShadowFloor [fx_bldg_floor..1.12].
    not_terr = b.emit_res(OP_LOGICAL_NOT, b.t_bool, cond_terr)
    is_lm_bldg = b.emit_res(OP_LOGICAL_AND, b.t_bool, cond_lm, not_terr)
    is_lm_bldg3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_lm_bldg, is_lm_bldg, is_lm_bldg)
    c_bsh_r = fx_bldg_floor
    c_bsh_g = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMIN, b.emit_res(OP_FADD, b.t_f32, fx_bldg_floor, b.const_f32(0.02)), c_f1)
    c_bsh_b = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMIN, b.emit_res(OP_FADD, b.t_f32, fx_bldg_floor, b.const_f32(0.05)), c_f1)
    c_bsun_r = b.const_f32(1.12)
    c_bsun_g = b.const_f32(1.09)
    c_bsun_b = b.const_f32(1.02)
    bldg_sh_col = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec3, c_bsh_r, c_bsh_g, c_bsh_b)
    bldg_sun_col = b.const_composite(b.t_vec3, [c_bsun_r, c_bsun_g, c_bsun_b])
    sun_mod_bldg = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FMIX, bldg_sh_col, bldg_sun_col, sun_vis3)
    sun_mod_lm = b.emit_res(OP_SELECT, b.t_vec3, is_lm_bldg3, sun_mod_bldg, sun_mod)
    sun_mod_eff = b.emit_res(OP_SELECT, b.t_vec3, sun_off3, c_one3, sun_mod_lm)
    lit_lm_shadowed = b.emit_res(OP_FMUL, b.t_vec3, lit_base_rgb, sun_mod_eff)

    # Physically consistent sun+shadow for non-lightmapped dynamic meshes (!use_lm)
    c_amb_tint = b.const_composite(b.t_vec3, [b.const_f32(0.96), b.const_f32(1.00), b.const_f32(1.06)])
    c_dir_tint = b.const_composite(b.t_vec3, [b.const_f32(1.22), b.const_f32(1.16), b.const_f32(1.04)])
    nonlm_amb = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, c_amb_tint, sun_amb)
    nonlm_dir_s = b.emit_res(OP_FMUL, b.t_f32, diff_term, sh_vis)
    nonlm_dir = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, c_dir_tint, nonlm_dir_s)
    nonlm_factor = b.emit_res(OP_FADD, b.t_vec3, nonlm_amb, nonlm_dir)
    lit_nonlm_raw = b.emit_res(OP_FMUL, b.t_vec3, base_rgb, nonlm_factor)
    lit_nonlm_shadowed = b.emit_res(OP_SELECT, b.t_vec3, sun_off3, c_zero3, lit_nonlm_raw)

    lit_base_shadowed = b.emit_res(OP_SELECT, b.t_vec3, use_lm3, lit_lm_shadowed, lit_nonlm_shadowed)
    lit_dyn_sum = b.emit_res(OP_FADD, b.t_vec3, lit_base_shadowed, dyn_lit)

    apply_post_si = b.emit_res(OP_LOGICAL_AND, b.t_bool, is_alpha_si, b.emit_res(OP_LOGICAL_AND, b.t_bool, use_lm, not_terr))
    apply_post_si3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, apply_post_si, apply_post_si, apply_post_si)
    # Etap 10.2 HDR Emissive boost in Dynamic mode driven live by fx_em_boost (default 1.85x)
    post_si_rgb = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, b.emit_res(OP_FMUL, b.t_vec3, base_rgb, si_mask_rgb), fx_em_boost)
    lit_dyn_si = b.emit_res(OP_SELECT, b.t_vec3, apply_post_si3, b.emit_res(OP_FADD, b.t_vec3, lit_dyn_sum, post_si_rgb), lit_dyn_sum)

    # Global sun Blinn-Phong specular (Dynamic mode, when !sun_off)
    c_sun_spec_g = b.const_f32(0.96)
    c_sun_spec_b = b.const_f32(0.88)
    c_sun_spec_col = b.const_composite(b.t_vec3, [c_f1, c_sun_spec_g, c_sun_spec_b])
    h_sun_raw = b.emit_res(OP_FADD, b.t_vec3, sun_n, view_to_cam)
    h_sun = b.safe_normalize_vec3(h_sun_raw, c_up, c_eps)
    ndoth_sun = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_DOT, b.t_f32, wn, h_sun), c_spec_eps)
    sun_spec_p = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_POW, ndoth_sun, spec_pow)
    sun_spec_gate = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_SMOOTHSTEP, c_f0, c_spec_edge, ndotl)
    sun_spec_w = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, sun_spec_p, sun_spec_gate), sun_vis)
    sun_spec_raw = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, c_sun_spec_col, sun_spec_w)
    sun_spec_rgb = b.emit_res(OP_SELECT, b.t_vec3, sun_off3, c_zero3, sun_spec_raw)

    spec_total_raw = b.emit_res(OP_FADD, b.t_vec3, phi_spec, sun_spec_rgb)
    spec_total = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, spec_total_raw, b.emit_res(OP_FMUL, b.t_f32, spec_eff, fx_spec_scale))
    lit_rgb_shadowed = b.emit_res(OP_FADD, b.t_vec3, lit_dyn_si, spec_total)

    # Debug View 6 (SunShadow): visualize exact CSM visibility tinted by cascade band (0=green, 1=cyan, 2=yellow, 3=magenta)
    c_csm_d0 = b.const_composite(b.t_vec3, [b.const_f32(0.35), b.const_f32(1.00), b.const_f32(0.45)])
    c_csm_d1 = b.const_composite(b.t_vec3, [b.const_f32(0.30), b.const_f32(0.90), b.const_f32(1.00)])
    c_csm_d2 = b.const_composite(b.t_vec3, [b.const_f32(1.00), b.const_f32(0.95), b.const_f32(0.30)])
    c_csm_d3 = b.const_composite(b.t_vec3, [b.const_f32(1.00), b.const_f32(0.40), b.const_f32(0.90)])
    csm_band_23 = b.emit_res(OP_SELECT, b.t_vec3, b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, in_c2, in_c2, in_c2), c_csm_d2, c_csm_d3)
    csm_band_123 = b.emit_res(OP_SELECT, b.t_vec3, b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, in_c1, in_c1, in_c1), c_csm_d1, csm_band_23)
    csm_band_col = b.emit_res(OP_SELECT, b.t_vec3, b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, in_c0, in_c0, in_c0), c_csm_d0, csm_band_123)
    csm_vis_shade = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMIX, b.const_f32(0.14), c_f1, sh_vis)
    csm_dbg_rgb = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, csm_band_col, csm_vis_shade)
    is_csm_dbg = b.emit_res(OP_LOGICAL_AND, b.t_bool, sh_en,
                            b.emit_res(OP_LOGICAL_AND, b.t_bool,
                                       b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, fx_dbg_view, b.const_f32(5.5)),
                                       b.emit_res(OP_FORD_LESS_THAN, b.t_bool, fx_dbg_view, b.const_f32(6.5))))
    is_csm_dbg3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_csm_dbg, is_csm_dbg, is_csm_dbg)
    lit_rgb_dyn_eff = b.emit_res(OP_SELECT, b.t_vec3, is_csm_dbg3, csm_dbg_rgb, lit_rgb_shadowed)
    lit_rgb = b.emit_res(OP_SELECT, b.t_vec3, sh_en3, lit_rgb_dyn_eff, lit_rgb_pre_shadow)

    # EmissiveColor self-illumination (mp_w > 0 => + base_rgb * mp_w; scaled by fx_em_boost * 1.18 in Dynamic mode)
    # SRC: ChromeEngine2.c:294228 (EmissiveColor), 322330-322455 (FUN_10244ff0 SetColorGen), RE-039B
    c_hdr_em = b.emit_res(OP_FMUL, b.t_f32, fx_em_boost, b.const_f32(1.18))
    c_hdr_fx = b.emit_res(OP_FMUL, b.t_f32, fx_em_boost, b.const_f32(0.97))
    c_fm15 = b.const_f32(-1.5)
    emissive_k_base = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, mp_w, c_f0)
    emissive_k = b.emit_res(OP_SELECT, b.t_f32, sh_en, b.emit_res(OP_FMUL, b.t_f32, emissive_k_base, c_hdr_em), emissive_k_base)
    emissive_rgb = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, base_rgb, emissive_k)
    lit_with_emissive = b.emit_res(OP_FADD, b.t_vec3, lit_rgb, emissive_rgb)

    is_sky = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, mp_w, c_fm05)
    is_sky3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_sky, is_sky, is_sky)
    is_hdr_fx = b.emit_res(OP_LOGICAL_AND, b.t_bool, sh_en, b.emit_res(OP_FORD_LESS_THAN, b.t_bool, mp_w, c_fm15))
    is_hdr_fx3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_hdr_fx, is_hdr_fx, is_hdr_fx)
    sky_or_fx_rgb = b.emit_res(OP_SELECT, b.t_vec3, is_hdr_fx3, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, base_rgb, c_hdr_fx), base_rgb)
    pre_fog_base = b.emit_res(OP_SELECT, b.t_vec3, is_sky3, sky_or_fx_rgb, lit_with_emissive)
    # Post-lightmap TMU2 ColorOp("mul_add", "texture", "tfactor", "current") (mp_y > 5.5):
    # SRC: ChromeEngine2.c:295499-295545 (ColorOp), 322330-322460 (FUN_10244ff0/FUN_102452f0),
    #      Data/Materials/Templates/_Pulsowanie.mtt:43-46
    post_mul_add_raw = b.emit_res(OP_FMUL, b.t_vec3, detail_rgb, tint_rgb)
    post_mul_add_rgb = b.emit_res(OP_SELECT, b.t_vec3, sh_en3,
                                  b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, post_mul_add_raw, c_hdr_em),
                                  post_mul_add_raw)
    pre_fog_plus_mul_add = b.emit_res(OP_FADD, b.t_vec3, pre_fog_base, post_mul_add_rgb)
    pre_fog_rgb = b.emit_res(OP_SELECT, b.t_vec3, is_post_mul_add3, pre_fog_plus_mul_add, pre_fog_base)

    # Linear Fog (RE-008 Section 3.2)
    dist = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_LENGTH, delta_p)

    p_fcol = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i6)
    fcol4 = b.emit_res(OP_LOAD, b.t_vec4, p_fcol)
    fcol_rgb = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, fcol4, fcol4, 0, 1, 2)
    fog_en = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fcol4, 3), c_f05)

    # Fog: Linear (type=1), Exp (type=2), Exp2 (type=3)
    # SRC: ChromeEngine2.c:284094-284152 (FUN_10214980 / FUN_10214a40 SetFog), RE-039A #7
    p_fpar = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i7)
    fpar4 = b.emit_res(OP_LOAD, b.t_vec4, p_fpar)
    f_near = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fpar4, 0)
    f_far = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fpar4, 1)
    f_type = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fpar4, 2)
    f_dens = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fpar4, 3)

    f_range = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_FSUB, b.t_f32, f_far, f_near), c_f1)
    f_raw = b.emit_res(OP_FDIV, b.t_f32, b.emit_res(OP_FSUB, b.t_f32, dist, f_near), f_range)
    f_lin = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, f_raw, c_f0, c_f1)

    d_dens = b.emit_res(OP_FMUL, b.t_f32, f_dens, dist)
    exp1 = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_EXP, b.emit_res(OP_FNEGATE, b.t_f32, d_dens))
    f_exp = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_FSUB, b.t_f32, c_f1, exp1), c_f0, c_f1)

    dd_sq = b.emit_res(OP_FMUL, b.t_f32, d_dens, d_dens)
    exp2 = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_EXP, b.emit_res(OP_FNEGATE, b.t_f32, dd_sq))
    f_exp2 = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_FSUB, b.t_f32, c_f1, exp2), c_f0, c_f1)

    is_fog_exp = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, f_type, c_f15)
    is_fog_exp2 = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, f_type, c_f25)
    f_exp_sel = b.emit_res(OP_SELECT, b.t_f32, is_fog_exp2, f_exp2, f_exp)
    f_fac = b.emit_res(OP_SELECT, b.t_f32, is_fog_exp, f_exp_sel, f_lin)
    f_fac3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec3, f_fac, f_fac, f_fac)

    is_black_fog = b.emit_res(OP_INOT_EQUAL, b.t_bool, b.emit_res(OP_BITWISE_AND, b.t_i32, fog_mode_i, b.c_i2), b.c_i0)
    is_norm_fog = b.emit_res(OP_LOGICAL_NOT, b.t_bool, b.emit_res(OP_INOT_EQUAL, b.t_bool, fog_mode_i, b.c_i0))
    apply_fog = b.emit_res(OP_LOGICAL_AND, b.t_bool, fog_en, b.emit_res(OP_LOGICAL_OR, b.t_bool, is_norm_fog, is_black_fog))
    is_black_fog3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_black_fog, is_black_fog, is_black_fog)
    apply_fog3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, apply_fog, apply_fog, apply_fog)

    target_fog_rgb = b.emit_res(OP_SELECT, b.t_vec3, is_black_fog3, c_zero3, fcol_rgb)
    fogged_rgb = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FMIX, pre_fog_rgb, target_fog_rgb, f_fac3)
    final_rgb = b.emit_res(OP_SELECT, b.t_vec3, apply_fog3, fogged_rgb, pre_fog_rgb)

    # Opaque materials (D3DRS_ALPHABLENDENABLE == FALSE, e.g. @SpecularMask.mtt / SpecularMask.psh:15 "+mov r0.a, c0.a")
    # set mp_z bit 8 (is_opaque_a) so out_col.a is 1.0 (specular mask in texture alpha must not punch holes in transparent 3D overlays).
    # SRC: Data/materials/Templates/SpecularMask.psh:14-15, Data/materials/Templates/@SpecularMask.mtt:2,76,144,
    #      ChromeEngine2.c:238932-238970 (FUN_101cf1c0: renderAfterSprites draws opaque meshes directly over backbuffer)
    final_a = b.emit_res(OP_SELECT, b.t_f32, is_opaque_a, c_f1, eff_a)
    out_c4 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, final_rgb, final_a)
    b.emit(OP_STORE, out_col, out_c4)

    # View-space normal (flipped on backfaces for two-sided CullMode::None) + material flag
    vn_raw = b.safe_normalize_vec3(b.emit_res(OP_LOAD, b.t_vec3, in_vn), c_fwd, c_eps)
    vn = b.emit_res(OP_SELECT, b.t_vec3, ff3, vn_raw, b.emit_res(OP_FNEGATE, b.t_vec3, vn_raw))
    terr_or_mesh = b.emit_res(OP_SELECT, b.t_f32, cond_terr, c_f1, c_f2)
    mat_flag = b.emit_res(OP_SELECT, b.t_f32, is_sky, c_f0, terr_or_mesh)
    out_n4 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, vn, mat_flag)
    b.emit(OP_STORE, out_nrm, out_n4)
    return b.build()


def build_composite_vert() -> list[int]:
    b = SpvBuilder(exec_model=0)
    c_f0 = b.const_f32(0.0)
    c_f1 = b.const_f32(1.0)
    c_f2 = b.const_f32(2.0)

    ptr_in_i32 = b.type_ptr(SC_INPUT, b.t_i32)
    in_vi = b.global_var(ptr_in_i32, SC_INPUT, True)
    b.decorate(in_vi, DEC_BUILTIN, BUILTIN_VERTEX_INDEX)

    t_per_vert = b.type_struct([b.t_vec4])
    b.decorate(t_per_vert, DEC_BLOCK)
    b.member_decorate(t_per_vert, 0, DEC_BUILTIN, BUILTIN_POSITION)
    ptr_out_pv = b.type_ptr(SC_OUTPUT, t_per_vert)
    ptr_out_v4 = b.type_ptr(SC_OUTPUT, b.t_vec4)
    ptr_out_v2 = b.type_ptr(SC_OUTPUT, b.t_vec2)
    out_pv = b.global_var(ptr_out_pv, SC_OUTPUT, True)
    out_uv = b.global_var(ptr_out_v2, SC_OUTPUT, True)
    b.decorate(out_uv, DEC_LOCATION, 0)

    vi = b.emit_res(OP_LOAD, b.t_i32, in_vi)
    vi_shl = b.emit_res(OP_SHIFT_LEFT_LOGICAL, b.t_i32, vi, b.c_i1)
    iu = b.emit_res(OP_BITWISE_AND, b.t_i32, vi_shl, b.c_i2)
    iv = b.emit_res(OP_BITWISE_AND, b.t_i32, vi, b.c_i2)
    fu = b.emit_res(OP_CONVERT_S_TO_F, b.t_f32, iu)
    fv = b.emit_res(OP_CONVERT_S_TO_F, b.t_f32, iv)
    uv = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec2, fu, fv)
    b.emit(OP_STORE, out_uv, uv)

    px = b.emit_res(OP_FSUB, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, fu, c_f2), c_f1)
    py = b.emit_res(OP_FSUB, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, fv, c_f2), c_f1)
    pos = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, px, py, c_f0, c_f1)
    p_gl_pos = b.emit_res(OP_ACCESS_CHAIN, ptr_out_v4, out_pv, b.c_i0)
    b.emit(OP_STORE, p_gl_pos, pos)
    return b.build()


def build_gtao_ssgi_frag() -> list[int]:
    """Etap 10.3: Half-res GTAO (horizon occlusion) + SSGI (wide 3D HDR radiance gather) on MRT."""
    b = SpvBuilder(exec_model=4)
    c_f0 = b.const_f32(0.0)
    c_f05 = b.const_f32(0.5)
    c_f1 = b.const_f32(1.0)
    c_f2 = b.const_f32(2.0)
    c_eps = b.const_f32(1e-6)
    c_zero3 = b.const_composite(b.t_vec3, [c_f0, c_f0, c_f0])
    c_fwd = b.const_composite(b.t_vec3, [c_f0, c_f0, c_f1])
    c_uv_lo = b.const_f32(0.002)
    c_uv_hi = b.const_f32(0.998)
    c_uv_lo2 = b.const_composite(b.t_vec2, [c_uv_lo, c_uv_lo])
    c_uv_hi2 = b.const_composite(b.t_vec2, [c_uv_hi, c_uv_hi])

    ptr_in_v2 = b.type_ptr(SC_INPUT, b.t_vec2)
    ptr_in_v4 = b.type_ptr(SC_INPUT, b.t_vec4)
    in_uv = b.global_var(ptr_in_v2, SC_INPUT, True)
    in_fc = b.global_var(ptr_in_v4, SC_INPUT, True)
    b.decorate(in_uv, DEC_LOCATION, 0)
    b.decorate(in_fc, DEC_BUILTIN, BUILTIN_FRAG_COORD)

    ptr_out_v4 = b.type_ptr(SC_OUTPUT, b.t_vec4)
    out_col = b.global_var(ptr_out_v4, SC_OUTPUT, True)
    b.decorate(out_col, DEC_LOCATION, 0)

    var_ubo, _, ptr_u_vec4 = b.add_scene_ubo()
    var_pc, ptr_pc_vec4 = b.add_post_push_constants()

    t_img = b.type_image_2d()
    t_samp_img = b.type_sampled_image(t_img)
    ptr_samp = b.type_ptr(SC_UNIFORM_CONSTANT, t_samp_img)
    s_col = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    s_nrm = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    s_dep = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    for idx, s in enumerate([s_col, s_nrm, s_dep]):
        b.decorate(s, DEC_DESCRIPTOR_SET, 1)
        b.decorate(s, DEC_BINDING, idx)

    # Extract projection matrix entries P[0][0], P[1][1], P[2][2], P[3][2]
    p_c0 = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i1, b.c_i0))
    p_c1 = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i1, b.c_i1))
    p_c2 = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i1, b.c_i2))
    p_c3 = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i1, b.c_i3))
    p00 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, p_c0, 0)
    p11 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, p_c1, 1)
    p22 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, p_c2, 2)
    p32 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, p_c3, 2)

    pc4 = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_pc_vec4, var_pc, b.c_i0))
    ao_radius = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 2)  # cm (e.g. 110.0)
    gi_falloff = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 3)  # cm (e.g. 360.0)

    uv = b.emit_res(OP_LOAD, b.t_vec2, in_uv)
    col_samp = b.emit_res(OP_LOAD, t_samp_img, s_col)
    nrm_samp = b.emit_res(OP_LOAD, t_samp_img, s_nrm)
    dep_samp = b.emit_res(OP_LOAD, t_samp_img, s_dep)

    nrm4_c = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, nrm_samp, uv)
    dep4_c = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, dep_samp, uv)
    mat_flag_c = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, nrm4_c, 3)
    is_geo_c = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, mat_flag_c, c_f05)
    is_geo_c3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_geo_c, is_geo_c, is_geo_c)

    n_c_raw = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, nrm4_c, nrm4_c, 0, 1, 2)
    n_c = b.safe_normalize_vec3(n_c_raw, c_fwd, c_eps)
    d_c_buf = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, dep4_c, 0)
    p_c, d_c_lin, c_is_top = b.reconstruct_view_pos(uv, d_c_buf, p00, p11, p22, p32, c_f1, c_f2, c_eps)

    # Interleaved Gradient Noise per-pixel rotation angle in [0, 2*PI]
    fc4 = b.emit_res(OP_LOAD, b.t_vec4, in_fc)
    fc_xy = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec2, fc4, fc4, 0, 1)
    c_ign_k = b.const_composite(b.t_vec2, [b.const_f32(0.06711056), b.const_f32(0.00583715)])
    c_ign_m = b.const_f32(52.9829189)
    c_2pi = b.const_f32(2.0 * math.pi)
    ign_d = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FRACT, b.emit_res(OP_DOT, b.t_f32, fc_xy, c_ign_k))
    ign = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FRACT, b.emit_res(OP_FMUL, b.t_f32, c_ign_m, ign_d))
    rot_ang = b.emit_res(OP_FMUL, b.t_f32, ign, c_2pi)
    cos_rot = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_COS, rot_ang)
    sin_rot = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_SIN, rot_ang)

    # Aspect ratio |p11 / p00| = width / height
    p00_abs = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FABS, p00), c_eps)
    p11_abs = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FABS, p11)
    aspect_f = b.emit_res(OP_FDIV, b.t_f32, p11_abs, p00_abs)

    # --- GTAO: 4 directions x 2 steps = 8 view-space horizon taps (fast & clean with bilateral blur) ---
    c_dmin = b.const_f32(10.0)
    c_rad_lo = b.const_f32(0.006)
    c_rad_hi = b.const_f32(0.085)
    c_ao_bias = b.const_f32(0.08)
    c_len_eps = b.const_f32(0.001)
    d_safe = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, d_c_lin, c_dmin)
    rad_raw = b.emit_res(OP_FDIV, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, ao_radius, p00_abs), c_f05), d_safe)
    rad_uv = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, rad_raw, c_rad_lo, c_rad_hi)
    rad_uv_y = b.emit_res(OP_FMUL, b.t_f32, rad_uv, aspect_f)

    ao_occ = c_f0
    for d_idx in range(4):
        base_a = d_idx * (math.pi * 0.5)
        dx0 = math.cos(base_a)
        dy0 = math.sin(base_a)
        c_dx = b.const_f32(dx0)
        c_dy = b.const_f32(dy0)
        # Rotate (dx0, dy0) by (cos_rot, sin_rot)
        rx = b.emit_res(OP_FSUB, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, c_dx, cos_rot), b.emit_res(OP_FMUL, b.t_f32, c_dy, sin_rot))
        ry = b.emit_res(OP_FADD, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, c_dx, sin_rot), b.emit_res(OP_FMUL, b.t_f32, c_dy, cos_rot))
        for step_f in (0.45, 1.0):
            c_st = b.const_f32(step_f)
            ou = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, rx, rad_uv), c_st)
            ov = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, ry, rad_uv_y), c_st)
            off2 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec2, ou, ov)
            uv_s = b.emit_res(OP_EXT_INST, b.t_vec2, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_FADD, b.t_vec2, uv, off2), c_uv_lo2, c_uv_hi2)
            ds4 = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, dep_samp, uv_s)
            ds_buf = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, ds4, 0)
            p_s, _, s_is_top = b.reconstruct_view_pos(uv_s, ds_buf, p00, p11, p22, p32, c_f1, c_f2, c_eps)
            same_layer_ao = b.emit_res(OP_LOGICAL_EQUAL, b.t_bool, c_is_top, s_is_top)
            vec_d = b.emit_res(OP_FSUB, b.t_vec3, p_s, p_c)
            dist_d = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_LENGTH, vec_d), c_len_eps)
            v_s = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, vec_d, b.emit_res(OP_FDIV, b.t_f32, c_f1, dist_d))
            ndotv = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_FSUB, b.t_f32, b.emit_res(OP_DOT, b.t_f32, n_c, v_s), c_ao_bias), c_f0)
            rat = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_FDIV, b.t_f32, dist_d, ao_radius), c_f0, c_f1)
            fall = b.emit_res(OP_FSUB, b.t_f32, c_f1, b.emit_res(OP_FMUL, b.t_f32, rat, rat))
            ao_tap = b.emit_res(OP_SELECT, b.t_f32, same_layer_ao, b.emit_res(OP_FMUL, b.t_f32, ndotv, fall), c_f0)
            ao_occ = b.emit_res(OP_FADD, b.t_f32, ao_occ, ao_tap)

    # Live GTAO/SSGI params from ubo.fx_params[0] (x=aoScale, y=aoMinFloor, z=ssgiEmissiveGain)
    fx0_ao = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i17, b.c_i0))
    c_ao_scale = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx0_ao, 0)
    c_ao_min = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx0_ao, 1)
    ao_vis = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP,
                        b.emit_res(OP_FSUB, b.t_f32, c_f1, b.emit_res(OP_FMUL, b.t_f32, ao_occ, c_ao_scale)),
                        c_ao_min, c_f1)

    # --- SSGI: 16 wide Vogel-disk 3D HDR radiance gather taps with soft anti-firefly knee ---
    c_emit_floor = b.const_f32(0.25)
    c_diff_bounce = b.const_f32(0.14)
    c_em_thresh = b.const_f32(0.80)
    c_em_cap = b.const_f32(2.5)
    c_em_gain = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx0_ao, 2)
    c_firefly_k = b.const_f32(0.22)

    gi_acc = c_zero3
    golden_angle = 2.399963229728653
    for i in range(16):
        t_frac = (i + 0.5) / 16.0
        r_gi = 0.025 + 0.255 * math.sqrt(t_frac)
        ang = i * golden_angle
        c_gx = b.const_f32(math.cos(ang) * r_gi)
        c_gy = b.const_f32(math.sin(ang) * r_gi)
        grx = b.emit_res(OP_FSUB, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, c_gx, cos_rot), b.emit_res(OP_FMUL, b.t_f32, c_gy, sin_rot))
        gry = b.emit_res(OP_FMUL, b.t_f32,
                         b.emit_res(OP_FADD, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, c_gx, sin_rot), b.emit_res(OP_FMUL, b.t_f32, c_gy, cos_rot)),
                         aspect_f)
        goff2 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec2, grx, gry)
        uv_g = b.emit_res(OP_EXT_INST, b.t_vec2, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_FADD, b.t_vec2, uv, goff2), c_uv_lo2, c_uv_hi2)

        gc4 = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, col_samp, uv_g)
        gn4 = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, nrm_samp, uv_g)
        gd4 = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, dep_samp, uv_g)

        g_col_raw = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, gc4, gc4, 0, 1, 2)
        g_r0 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, g_col_raw, 0)
        g_g0 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, g_col_raw, 1)
        g_b0 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, g_col_raw, 2)
        g_peak = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, g_r0,
                            b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, g_g0, g_b0))
        # Soft Reinhard knee prevents single bright-pixel fireflies from blowing up variance
        g_soft = b.emit_res(OP_FDIV, b.t_f32, c_f1, b.emit_res(OP_FADD, b.t_f32, c_f1, b.emit_res(OP_FMUL, b.t_f32, g_peak, c_firefly_k)))
        g_col = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, g_col_raw, g_soft)
        g_nrm = b.safe_normalize_vec3(b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, gn4, gn4, 0, 1, 2), c_fwd, c_eps)
        g_is_geo = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, gn4, 3), c_f05)
        g_dep = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, gd4, 0)
        p_g, _, g_is_top = b.reconstruct_view_pos(uv_g, g_dep, p00, p11, p22, p32, c_f1, c_f2, c_eps)
        same_layer_gi = b.emit_res(OP_LOGICAL_EQUAL, b.t_bool, c_is_top, g_is_top)
        g_valid = b.emit_res(OP_LOGICAL_AND, b.t_bool, g_is_geo, same_layer_gi)

        l_vec = b.emit_res(OP_FSUB, b.t_vec3, p_g, p_c)
        l_dist = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_LENGTH, l_vec), c_f1)
        l_dir = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, l_vec, b.emit_res(OP_FDIV, b.t_f32, c_f1, l_dist))
        neg_ldir = b.emit_res(OP_FNEGATE, b.t_vec3, l_dir)

        cos_r = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_DOT, b.t_f32, n_c, l_dir), c_f0)
        cos_e = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_DOT, b.t_f32, g_nrm, neg_ldir), c_emit_floor)
        dr = b.emit_res(OP_FDIV, b.t_f32, l_dist, gi_falloff)
        g_att = b.emit_res(OP_FDIV, b.t_f32, c_f1, b.emit_res(OP_FADD, b.t_f32, c_f1, b.emit_res(OP_FMUL, b.t_f32, dr, dr)))
        g_em = b.emit_res(OP_FADD, b.t_f32, c_diff_bounce,
                          b.emit_res(OP_FMUL, b.t_f32, c_em_gain,
                                     b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_FSUB, b.t_f32, g_peak, c_em_thresh), c_f0, c_em_cap)))
        w_raw = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, cos_r, cos_e), b.emit_res(OP_FMUL, b.t_f32, g_att, g_em))
        w_eff = b.emit_res(OP_SELECT, b.t_f32, g_valid, w_raw, c_f0)
        gi_acc = b.emit_res(OP_FADD, b.t_vec3, gi_acc, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, g_col, w_eff))

    c_gi_norm = b.const_f32(3.6 / 16.0)
    gi_out = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, gi_acc, c_gi_norm)
    final_gi = b.emit_res(OP_SELECT, b.t_vec3, is_geo_c3, gi_out, c_zero3)
    final_ao = b.emit_res(OP_SELECT, b.t_f32, is_geo_c, ao_vis, c_f1)
    b.emit(OP_STORE, out_col, b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, final_gi, final_ao))
    return b.build()


def build_gtao_ssgi_blur_frag() -> list[int]:
    """Etap 10.3: 3x3 A-Trous depth/normal/layer bilateral denoiser (supports giOnly mode via pc.w > 0.5 to keep GTAO crisp)."""
    b = SpvBuilder(exec_model=4)
    c_f0 = b.const_f32(0.0)
    c_f05 = b.const_f32(0.5)
    c_f1 = b.const_f32(1.0)
    c_f2 = b.const_f32(2.0)
    c_eps = b.const_f32(1e-6)
    c_w_eps = b.const_f32(1e-4)
    c_d_rel = b.const_f32(0.12)
    c_d_min = b.const_f32(18.0)
    c_uv_lo = b.const_f32(0.001)
    c_uv_hi = b.const_f32(0.999)
    c_uv_lo2 = b.const_composite(b.t_vec2, [c_uv_lo, c_uv_lo])
    c_uv_hi2 = b.const_composite(b.t_vec2, [c_uv_hi, c_uv_hi])
    c_zero4 = b.const_composite(b.t_vec4, [c_f0, c_f0, c_f0, c_f0])
    c_fwd = b.const_composite(b.t_vec3, [c_f0, c_f0, c_f1])

    ptr_in_v2 = b.type_ptr(SC_INPUT, b.t_vec2)
    in_uv = b.global_var(ptr_in_v2, SC_INPUT, True)
    b.decorate(in_uv, DEC_LOCATION, 0)

    ptr_out_v4 = b.type_ptr(SC_OUTPUT, b.t_vec4)
    out_col = b.global_var(ptr_out_v4, SC_OUTPUT, True)
    b.decorate(out_col, DEC_LOCATION, 0)

    var_ubo, _, ptr_u_vec4 = b.add_scene_ubo()
    var_pc, ptr_pc_vec4 = b.add_post_push_constants()

    t_img = b.type_image_2d()
    t_samp_img = b.type_sampled_image(t_img)
    ptr_samp = b.type_ptr(SC_UNIFORM_CONSTANT, t_samp_img)
    s_raw = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    s_nrm = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    s_dep = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    for idx, s in enumerate([s_raw, s_nrm, s_dep]):
        b.decorate(s, DEC_DESCRIPTOR_SET, 1)
        b.decorate(s, DEC_BINDING, idx)

    p_c2 = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i1, b.c_i2))
    p_c3 = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i1, b.c_i3))
    p22 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, p_c2, 2)
    p32 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, p_c3, 2)

    pc4 = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_pc_vec4, var_pc, b.c_i0))
    inv_w = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 0)
    inv_h = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 1)
    stride = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 2)
    gi_only_f = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 3)
    gi_only = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, gi_only_f, c_f05)
    step_u = b.emit_res(OP_FMUL, b.t_f32, inv_w, stride)
    step_v = b.emit_res(OP_FMUL, b.t_f32, inv_h, stride)

    uv = b.emit_res(OP_LOAD, b.t_vec2, in_uv)
    raw_samp = b.emit_res(OP_LOAD, t_samp_img, s_raw)
    nrm_samp = b.emit_res(OP_LOAD, t_samp_img, s_nrm)
    dep_samp = b.emit_res(OP_LOAD, t_samp_img, s_dep)

    v_center = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, raw_samp, uv)
    ao_center = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, v_center, 3)
    nrm4_c = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, nrm_samp, uv)
    dep4_c = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, dep_samp, uv)
    n_c = b.safe_normalize_vec3(b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, nrm4_c, nrm4_c, 0, 1, 2), c_fwd, c_eps)
    dc_buf = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, dep4_c, 0)
    dc_ndc, dc_is_top = b.unpack_reversed_z_depth(dc_buf)
    dc_lin = b.emit_res(OP_FDIV, b.t_f32, p32, b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_FADD, b.t_f32, dc_ndc, p22), c_eps))
    d_sigma = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_FMUL, b.t_f32, dc_lin, c_d_rel), c_d_min)

    acc = c_zero4
    w_sum = c_f0
    for dy in (-1, 0, 1):
        c_dy = b.const_f32(float(dy))
        ov = b.emit_res(OP_FMUL, b.t_f32, c_dy, step_v)
        for dx in (-1, 0, 1):
            c_dx = b.const_f32(float(dx))
            ou = b.emit_res(OP_FMUL, b.t_f32, c_dx, step_u)
            off2 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec2, ou, ov)
            uv_s = b.emit_res(OP_EXT_INST, b.t_vec2, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_FADD, b.t_vec2, uv, off2), c_uv_lo2, c_uv_hi2)
            v_s = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, raw_samp, uv_s)
            n4_s = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, nrm_samp, uv_s)
            d4_s = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, dep_samp, uv_s)
            n_s = b.safe_normalize_vec3(b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, n4_s, n4_s, 0, 1, 2), c_fwd, c_eps)
            ds_buf = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, d4_s, 0)
            ds_ndc, ds_is_top = b.unpack_reversed_z_depth(ds_buf)
            same_layer_bl = b.emit_res(OP_LOGICAL_EQUAL, b.t_bool, dc_is_top, ds_is_top)
            ds_lin = b.emit_res(OP_FDIV, b.t_f32, p32, b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_FADD, b.t_f32, ds_ndc, p22), c_eps))
            d_diff = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FABS, b.emit_res(OP_FSUB, b.t_f32, ds_lin, dc_lin))
            w_d = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_EXP, b.emit_res(OP_FNEGATE, b.t_f32, b.emit_res(OP_FDIV, b.t_f32, d_diff, d_sigma)))
            nd = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_DOT, b.t_f32, n_s, n_c), c_f0)
            nd2 = b.emit_res(OP_FMUL, b.t_f32, nd, nd)
            w_n = b.emit_res(OP_FMUL, b.t_f32, nd2, nd2)
            # 3x3 binomial A-Trous kernel (1/4, 1/8, 1/16) guarantees smooth gap-free multi-scale denoising
            w_kern = 0.25 if (dx == 0 and dy == 0) else (0.125 if (dx == 0 or dy == 0) else 0.0625)
            c_wsp = b.const_f32(w_kern)
            w_raw = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, w_d, w_n), c_wsp)
            w = b.emit_res(OP_SELECT, b.t_f32, same_layer_bl, w_raw, c_f0)
            acc = b.emit_res(OP_FADD, b.t_vec4, acc, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec4, v_s, w))
            w_sum = b.emit_res(OP_FADD, b.t_f32, w_sum, w)

    inv_wsum = b.emit_res(OP_FDIV, b.t_f32, c_f1, b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, w_sum, c_w_eps))
    blurred = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec4, acc, inv_wsum)
    blurred_rgb = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, blurred, blurred, 0, 1, 2)
    blurred_ao = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, blurred, 3)
    out_ao = b.emit_res(OP_SELECT, b.t_f32, gi_only, ao_center, blurred_ao)
    b.emit(OP_STORE, out_col, b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, blurred_rgb, out_ao))
    return b.build()


def build_bloom_bright_frag() -> list[int]:
    """Etap 10.2: 4-tap HDR bright-pass filter with soft knee threshold & anti-firefly clamp."""
    b = SpvBuilder(exec_model=4)
    c_f0 = b.const_f32(0.0)
    c_f025 = b.const_f32(0.25)
    c_f05 = b.const_f32(0.5)
    c_f1 = b.const_f32(1.0)
    c_f2 = b.const_f32(2.0)
    c_f4 = b.const_f32(4.0)
    c_eps = b.const_f32(1e-4)
    c_cap = b.const_f32(12.0)
    c_cap3 = b.const_composite(b.t_vec3, [c_cap, c_cap, c_cap])
    c_zero3 = b.const_composite(b.t_vec3, [c_f0, c_f0, c_f0])

    ptr_in_v2 = b.type_ptr(SC_INPUT, b.t_vec2)
    in_uv = b.global_var(ptr_in_v2, SC_INPUT, True)
    b.decorate(in_uv, DEC_LOCATION, 0)

    ptr_out_v4 = b.type_ptr(SC_OUTPUT, b.t_vec4)
    out_col = b.global_var(ptr_out_v4, SC_OUTPUT, True)
    b.decorate(out_col, DEC_LOCATION, 0)

    var_pc, ptr_pc_vec4 = b.add_post_push_constants()

    t_img = b.type_image_2d()
    t_samp_img = b.type_sampled_image(t_img)
    ptr_samp = b.type_ptr(SC_UNIFORM_CONSTANT, t_samp_img)
    s_src = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    b.decorate(s_src, DEC_DESCRIPTOR_SET, 1)
    b.decorate(s_src, DEC_BINDING, 0)

    pc4 = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_pc_vec4, var_pc, b.c_i0))
    du = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 0), c_f05)
    dv = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 1), c_f05)
    thresh = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 2)  # 1.05
    knee = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 3)    # 0.35

    uv = b.emit_res(OP_LOAD, b.t_vec2, in_uv)
    samp = b.emit_res(OP_LOAD, t_samp_img, s_src)
    ndu = b.emit_res(OP_FNEGATE, b.t_f32, du)
    ndv = b.emit_res(OP_FNEGATE, b.t_f32, dv)

    acc = c_zero3
    for ox, oy in ((ndu, ndv), (du, ndv), (ndu, dv), (du, dv)):
        off = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec2, ox, oy)
        t4 = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, samp, b.emit_res(OP_FADD, b.t_vec2, uv, off))
        t3 = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, t4, t4, 0, 1, 2)
        t3_c = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FCLAMP, t3, c_zero3, c_cap3)
        acc = b.emit_res(OP_FADD, b.t_vec3, acc, t3_c)
    avg = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, acc, c_f025)

    r = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, avg, 0)
    g = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, avg, 1)
    bl = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, avg, 2)
    br = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, r, b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, g, bl))

    knee2 = b.emit_res(OP_FMUL, b.t_f32, knee, c_f2)
    knee4 = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_FMUL, b.t_f32, knee, c_f4), c_eps)
    rq_raw = b.emit_res(OP_FSUB, b.t_f32, br, b.emit_res(OP_FSUB, b.t_f32, thresh, knee))
    rq = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, rq_raw, c_f0, knee2)
    soft = b.emit_res(OP_FDIV, b.t_f32, b.emit_res(OP_FMUL, b.t_f32, rq, rq), knee4)
    contrib = b.emit_res(OP_FDIV, b.t_f32,
                         b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, soft, b.emit_res(OP_FSUB, b.t_f32, br, thresh)),
                         b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, br, c_eps))
    out_rgb = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, avg, contrib)
    b.emit(OP_STORE, out_col, b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, out_rgb, c_f1))
    return b.build()


def build_bloom_down_frag() -> list[int]:
    """Etap 10.2: 4-tap bilinear box downsample for HDR Bloom pyramid."""
    b = SpvBuilder(exec_model=4)
    c_f0 = b.const_f32(0.0)
    c_f025 = b.const_f32(0.25)
    c_f1 = b.const_f32(1.0)
    c_zero3 = b.const_composite(b.t_vec3, [c_f0, c_f0, c_f0])

    ptr_in_v2 = b.type_ptr(SC_INPUT, b.t_vec2)
    in_uv = b.global_var(ptr_in_v2, SC_INPUT, True)
    b.decorate(in_uv, DEC_LOCATION, 0)

    ptr_out_v4 = b.type_ptr(SC_OUTPUT, b.t_vec4)
    out_col = b.global_var(ptr_out_v4, SC_OUTPUT, True)
    b.decorate(out_col, DEC_LOCATION, 0)

    var_pc, ptr_pc_vec4 = b.add_post_push_constants()

    t_img = b.type_image_2d()
    t_samp_img = b.type_sampled_image(t_img)
    ptr_samp = b.type_ptr(SC_UNIFORM_CONSTANT, t_samp_img)
    s_src = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    b.decorate(s_src, DEC_DESCRIPTOR_SET, 1)
    b.decorate(s_src, DEC_BINDING, 0)

    pc4 = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_pc_vec4, var_pc, b.c_i0))
    du = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 0)
    dv = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 1)
    ndu = b.emit_res(OP_FNEGATE, b.t_f32, du)
    ndv = b.emit_res(OP_FNEGATE, b.t_f32, dv)

    uv = b.emit_res(OP_LOAD, b.t_vec2, in_uv)
    samp = b.emit_res(OP_LOAD, t_samp_img, s_src)
    acc = c_zero3
    for ox, oy in ((ndu, ndv), (du, ndv), (ndu, dv), (du, dv)):
        off = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec2, ox, oy)
        t4 = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, samp, b.emit_res(OP_FADD, b.t_vec2, uv, off))
        acc = b.emit_res(OP_FADD, b.t_vec3, acc, b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, t4, t4, 0, 1, 2))
    out_rgb = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, acc, c_f025)
    b.emit(OP_STORE, out_col, b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, out_rgb, c_f1))
    return b.build()


def build_bloom_up_frag() -> list[int]:
    """Etap 10.2: 9-tap smooth tent-filter upsample (additive blended onto higher mip)."""
    b = SpvBuilder(exec_model=4)
    c_f0 = b.const_f32(0.0)
    c_f1 = b.const_f32(1.0)
    c_f15 = b.const_f32(1.5)
    c_inv16 = b.const_f32(1.0 / 16.0)
    c_zero3 = b.const_composite(b.t_vec3, [c_f0, c_f0, c_f0])

    ptr_in_v2 = b.type_ptr(SC_INPUT, b.t_vec2)
    in_uv = b.global_var(ptr_in_v2, SC_INPUT, True)
    b.decorate(in_uv, DEC_LOCATION, 0)

    ptr_out_v4 = b.type_ptr(SC_OUTPUT, b.t_vec4)
    out_col = b.global_var(ptr_out_v4, SC_OUTPUT, True)
    b.decorate(out_col, DEC_LOCATION, 0)

    var_pc, ptr_pc_vec4 = b.add_post_push_constants()

    t_img = b.type_image_2d()
    t_samp_img = b.type_sampled_image(t_img)
    ptr_samp = b.type_ptr(SC_UNIFORM_CONSTANT, t_samp_img)
    s_src = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    b.decorate(s_src, DEC_DESCRIPTOR_SET, 1)
    b.decorate(s_src, DEC_BINDING, 0)

    pc4 = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_pc_vec4, var_pc, b.c_i0))
    du = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 0), c_f15)
    dv = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, pc4, 1), c_f15)
    ndu = b.emit_res(OP_FNEGATE, b.t_f32, du)
    ndv = b.emit_res(OP_FNEGATE, b.t_f32, dv)

    uv = b.emit_res(OP_LOAD, b.t_vec2, in_uv)
    samp = b.emit_res(OP_LOAD, t_samp_img, s_src)
    taps = [
        (ndu, ndv, 1.0), (c_f0, ndv, 2.0), (du, ndv, 1.0),
        (ndu, c_f0, 2.0), (c_f0, c_f0, 4.0), (du, c_f0, 2.0),
        (ndu, dv, 1.0), (c_f0, dv, 2.0), (du, dv, 1.0),
    ]
    acc = c_zero3
    for ox, oy, wt in taps:
        off = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec2, ox, oy)
        t4 = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, samp, b.emit_res(OP_FADD, b.t_vec2, uv, off))
        t3 = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, t4, t4, 0, 1, 2)
        c_wt = b.const_f32(wt)
        acc = b.emit_res(OP_FADD, b.t_vec3, acc, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, t3, c_wt))
    out_rgb = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, acc, c_inv16)
    b.emit(OP_STORE, out_col, b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, out_rgb, c_f1))
    return b.build()


def build_composite_frag() -> list[int]:
    b = SpvBuilder(exec_model=4)
    c_f0 = b.const_f32(0.0)
    c_f05 = b.const_f32(0.5)
    c_f1 = b.const_f32(1.0)
    c_f15 = b.const_f32(1.5)
    c_f25 = b.const_f32(2.5)
    c_eps = b.const_f32(1e-6)
    c_eps3 = b.const_composite(b.t_vec3, [c_eps, c_eps, c_eps])
    c_one3 = b.const_composite(b.t_vec3, [c_f1, c_f1, c_f1])
    c_half3 = b.const_composite(b.t_vec3, [c_f05, c_f05, c_f05])

    ptr_in_v2 = b.type_ptr(SC_INPUT, b.t_vec2)
    in_uv = b.global_var(ptr_in_v2, SC_INPUT, True)
    b.decorate(in_uv, DEC_LOCATION, 0)

    ptr_out_v4 = b.type_ptr(SC_OUTPUT, b.t_vec4)
    out_col = b.global_var(ptr_out_v4, SC_OUTPUT, True)
    b.decorate(out_col, DEC_LOCATION, 0)

    var_ubo, _, ptr_u_vec4 = b.add_scene_ubo()

    t_img = b.type_image_2d()
    t_samp_img = b.type_sampled_image(t_img)
    ptr_samp = b.type_ptr(SC_UNIFORM_CONSTANT, t_samp_img)
    s_col = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    s_nrm = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    s_dep = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    s_gtao = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    s_bloom = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    for idx, s in enumerate([s_col, s_nrm, s_dep, s_gtao, s_bloom]):
        b.decorate(s, DEC_DESCRIPTOR_SET, 1)
        b.decorate(s, DEC_BINDING, idx)

    uv = b.emit_res(OP_LOAD, b.t_vec2, in_uv)
    col = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, b.emit_res(OP_LOAD, t_samp_img, s_col), uv)
    nrm = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, b.emit_res(OP_LOAD, t_samp_img, s_nrm), uv)
    dep = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, b.emit_res(OP_LOAD, t_samp_img, s_dep), uv)
    gtao4 = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, b.emit_res(OP_LOAD, t_samp_img, s_gtao), uv)
    bloom4 = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, b.emit_res(OP_LOAD, t_samp_img, s_bloom), uv)

    col_rgb = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, col, col, 0, 1, 2)
    nrm_xyz = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, nrm, nrm, 0, 1, 2)
    mat_flag = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, nrm, 3)
    nrm_vis = b.emit_res(OP_FADD, b.t_vec3, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, nrm_xyz, c_f05), c_half3)
    dep_r = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, dep, 0)
    dep_vis = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec3, dep_r, dep_r, dep_r)

    gi_rgb = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, gtao4, gtao4, 0, 1, 2)
    ao_val = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, gtao4, 3)
    bloom_rgb = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, bloom4, bloom4, 0, 1, 2)

    # Read dyn_light_meta.z = gammaExponent (ApplyGammaRamp), dyn_light_meta.w = postProcessEnabled (Dynamic mode)
    # SRC: ChromeEngine2.c:244737-244799 (FUN_101d6a10 SetGammaRamp)
    p_lmeta = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i8)
    lmeta = b.emit_res(OP_LOAD, b.t_vec4, p_lmeta)
    gamma_exp_raw = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, lmeta, 2)
    post_en_f = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, lmeta, 3)
    post_en = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, post_en_f, c_f05)
    post_en3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, post_en, post_en, post_en)

    # Etap 10.2 + 10.3: Combine HDR Scene + GTAO + SSGI + Multi-Mip Bloom -> ACES Filmic Tone Mapping
    is_geo = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, mat_flag, c_f05)
    is_geo3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_geo, is_geo, is_geo)
    col_r = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, col_rgb, 0)
    col_g = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, col_rgb, 1)
    col_b = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, col_rgb, 2)
    col_max = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, col_r, b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, col_g, col_b))
    c_em_cut = b.const_f32(0.85)
    em_mask = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_FSUB, b.t_f32, col_max, c_em_cut), c_f0, c_f1)
    ao_eff = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMIX, ao_val, c_f1, em_mask)

    # Read live Graphics Studio parameters from ubo.fx_params[0..3]
    fx0_c = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i17, b.c_i0))
    fx1_c = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i17, b.c_i1))
    fx2_c = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i17, b.c_i2))
    fx3_c = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i17, b.c_i3))
    c_gi_str = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx0_c, 3)
    c_bl_geo = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx1_c, 0)
    c_bl_sky = b.emit_res(OP_FMUL, b.t_f32, c_bl_geo, b.const_f32(0.42))
    c_exp_c = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx2_c, 1)
    tm_mode_f = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx2_c, 2)
    depth_vis_max = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx2_c, 3), b.const_f32(100.0))
    dbg_view_f = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx3_c, 0)
    split_en_f = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx3_c, 1)
    split_pos = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, fx3_c, 2)

    # Linearize Reversed-Z depth (unpacking world [0.00..0.90] vs always_on_top [0.90..1.00]) for Depth & Depth+FX views
    p_c2 = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i1, b.c_i2))
    p_c3 = b.emit_res(OP_LOAD, b.t_vec4, b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i1, b.c_i3))
    p22 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, p_c2, 2)
    p32 = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, p_c3, 2)
    dep_ndc, _ = b.unpack_reversed_z_depth(dep_r)
    dep_den = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_FADD, b.t_f32, dep_ndc, p22), c_eps)
    dep_lin = b.emit_res(OP_FDIV, b.t_f32, p32, dep_den)
    dep_norm = b.emit_res(OP_FSUB, b.t_f32, c_f1, b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_FDIV, b.t_f32, dep_lin, depth_vis_max), c_f0, c_f1))
    dep_lin_vis = b.emit_res(OP_SELECT, b.t_vec3, is_geo3, b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec3, dep_norm, dep_norm, dep_norm), b.const_composite(b.t_vec3, [c_f0, c_f0, c_f0]))

    geo_base = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, col_rgb, ao_eff)
    geo_gi = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, gi_rgb, b.emit_res(OP_FMUL, b.t_f32, ao_eff, c_gi_str))
    geo_bl = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, bloom_rgb, c_bl_geo)
    hdr_geo = b.emit_res(OP_FADD, b.t_vec3, b.emit_res(OP_FADD, b.t_vec3, geo_base, geo_gi), geo_bl)
    hdr_sky = b.emit_res(OP_FADD, b.t_vec3, col_rgb, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, bloom_rgb, c_bl_sky))
    hdr_rgb = b.emit_res(OP_SELECT, b.t_vec3, is_geo3, hdr_geo, hdr_sky)

    # sRGB -> Linear -> Selectable Tone Mapper (0=ShoulderC1, 1=ACES Filmic, 2=Linear) -> sRGB
    c_g22 = b.const_f32(2.2)
    c_inv22 = b.const_f32(1.0 / 2.2)
    c_g22_3 = b.const_composite(b.t_vec3, [c_g22, c_g22, c_g22])
    c_inv22_3 = b.const_composite(b.t_vec3, [c_inv22, c_inv22, c_inv22])
    c_kstart = b.const_f32(0.55)
    c_inv_head = b.const_f32(1.0 / (1.0 - 0.55))
    c_kstart3 = b.const_composite(b.t_vec3, [c_kstart, c_kstart, c_kstart])
    c_one3_tm = b.const_composite(b.t_vec3, [c_f1, c_f1, c_f1])

    hdr_pos = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FMAX, hdr_rgb, c_eps3)
    lin_raw = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_POW, hdr_pos, c_g22_3)
    lin_rgb = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, lin_raw, c_exp_c)

    # Mode 0: Toe-preserving C1 Filmic Shoulder
    lin_over = b.emit_res(OP_FSUB, b.t_vec3, lin_rgb, c_kstart3)
    lin_over_pos = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FMAX, lin_over, c_eps3)
    sh_den = b.emit_res(OP_FADD, b.t_vec3, c_one3_tm, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, lin_over_pos, c_inv_head))
    sh_val = b.emit_res(OP_FADD, b.t_vec3, c_kstart3, b.emit_res(OP_FDIV, b.t_vec3, lin_over_pos, sh_den))
    is_hi = b.emit_res(OP_FORD_GREATER_THAN, b.t_bvec3, lin_rgb, c_kstart3)
    tm_shoulder = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FCLAMP,
                             b.emit_res(OP_SELECT, b.t_vec3, is_hi, sh_val, lin_rgb), c_eps3, c_one3)

    # Mode 1: Narkowicz 2015 ACES Filmic
    c_a = b.const_f32(2.51)
    c_b3 = b.const_composite(b.t_vec3, [b.const_f32(0.03)] * 3)
    c_c = b.const_f32(2.43)
    c_d3 = b.const_composite(b.t_vec3, [b.const_f32(0.59)] * 3)
    c_e3 = b.const_composite(b.t_vec3, [b.const_f32(0.14)] * 3)
    ac_num = b.emit_res(OP_FMUL, b.t_vec3, lin_rgb, b.emit_res(OP_FADD, b.t_vec3, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, lin_rgb, c_a), c_b3))
    ac_den = b.emit_res(OP_FADD, b.t_vec3, b.emit_res(OP_FMUL, b.t_vec3, lin_rgb, b.emit_res(OP_FADD, b.t_vec3, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, lin_rgb, c_c), c_d3)), c_e3)
    tm_aces = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_FDIV, b.t_vec3, ac_num, ac_den), c_eps3, c_one3)

    # Mode 2: Clamped Linear
    tm_linear = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FCLAMP, lin_rgb, c_eps3, c_one3)

    is_tm0 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, tm_mode_f, c_f05)
    is_tm1 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, tm_mode_f, c_f15)
    is_tm0_3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_tm0, is_tm0, is_tm0)
    is_tm1_3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_tm1, is_tm1, is_tm1)
    tm_12 = b.emit_res(OP_SELECT, b.t_vec3, is_tm1_3, tm_aces, tm_linear)
    tm_lin = b.emit_res(OP_SELECT, b.t_vec3, is_tm0_3, tm_shoulder, tm_12)
    mapped_rgb = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_POW, tm_lin, c_inv22_3)

    # Static mode (post_en == false) keeps exact DX8 col_rgb!
    scene_rgb = b.emit_res(OP_SELECT, b.t_vec3, post_en3, mapped_rgb, col_rgb)

    # Graphics Studio Debug Views (0=Final, 1=Depth, 2=Normals, 3=GTAO, 4=SSGI, 5=Bloom, 6=SunCSM, 7=BaseHDR, 8=Depth+FX)
    zero3_c = b.const_composite(b.t_vec3, [c_f0, c_f0, c_f0])
    v_gtao = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec3, ao_eff, ao_eff, ao_eff)
    gi_vis_scale = b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, c_gi_str, b.const_f32(0.72)), c_f15)
    v_ssgi = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, gi_rgb, gi_vis_scale), zero3_c, c_one3)
    bl_vis_scale = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, b.emit_res(OP_FMUL, b.t_f32, c_bl_geo, c_f25), b.const_f32(0.60))
    v_bloom = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FCLAMP, b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, bloom_rgb, bl_vis_scale), zero3_c, c_one3)
    v_base = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FCLAMP, col_rgb, zero3_c, c_one3)
    # Depth+FX: cool-tinted linear depth * GTAO + vivid SSGI & Bloom overlay
    c_dep_tint = b.const_composite(b.t_vec3, [b.const_f32(0.72), b.const_f32(0.84), b.const_f32(0.98)])
    dep_fx_base = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, b.emit_res(OP_FMUL, b.t_vec3, dep_lin_vis, c_dep_tint), ao_eff)
    dep_fx_gi = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, gi_rgb, b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, c_gi_str, c_f05), b.const_f32(1.6)))
    dep_fx_bl = b.emit_res(OP_VECTOR_TIMES_SCALAR, b.t_vec3, bloom_rgb, b.emit_res(OP_FMUL, b.t_f32, b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FMAX, c_bl_geo, b.const_f32(0.20)), b.const_f32(2.2)))
    v_dep_fx = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FCLAMP,
                          b.emit_res(OP_FADD, b.t_vec3, b.emit_res(OP_FADD, b.t_vec3, dep_fx_base, dep_fx_gi), dep_fx_bl),
                          zero3_c, c_one3)

    def sel_if_lt(val_f: int, thresh: float, a_v3: int, b_v3: int) -> int:
        cond = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, val_f, b.const_f32(thresh))
        cond3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, cond, cond, cond)
        return b.emit_res(OP_SELECT, b.t_vec3, cond3, a_v3, b_v3)

    dbg_78 = sel_if_lt(dbg_view_f, 7.5, v_base, v_dep_fx)
    dbg_68 = sel_if_lt(dbg_view_f, 6.5, v_base, dbg_78)
    dbg_58 = sel_if_lt(dbg_view_f, 5.5, v_bloom, dbg_68)
    dbg_48 = sel_if_lt(dbg_view_f, 4.5, v_ssgi, dbg_58)
    dbg_38 = sel_if_lt(dbg_view_f, 3.5, v_gtao, dbg_48)
    dbg_28 = sel_if_lt(dbg_view_f, 2.5, nrm_vis, dbg_38)
    dbg_18 = sel_if_lt(dbg_view_f, 1.5, dep_lin_vis, dbg_28)
    active_rgb = sel_if_lt(dbg_view_f, 0.5, scene_rgb, dbg_18)

    # ReShade Split-Screen A/B comparison (Left: Base/Depth | Right: Active Effect/View + crisp vertical divider)
    uv_x = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, uv, 0)
    is_split = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, split_en_f, c_f05)
    is_left = b.emit_res(OP_LOGICAL_AND, b.t_bool, is_split, b.emit_res(OP_FORD_LESS_THAN, b.t_bool, uv_x, split_pos))
    is_left3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_left, is_left, is_left)
    is_dep_fx_mode = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, dbg_view_f, b.const_f32(7.5))
    is_dep_fx3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_dep_fx_mode, is_dep_fx_mode, is_dep_fx_mode)
    left_rgb = b.emit_res(OP_SELECT, b.t_vec3, is_dep_fx3, dep_lin_vis, v_base)
    split_rgb = b.emit_res(OP_SELECT, b.t_vec3, is_left3, left_rgb, active_rgb)
    div_dist = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FABS, b.emit_res(OP_FSUB, b.t_f32, uv_x, split_pos))
    is_div = b.emit_res(OP_LOGICAL_AND, b.t_bool, is_split, b.emit_res(OP_FORD_LESS_THAN, b.t_bool, div_dist, b.const_f32(0.0012)))
    is_div3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_div, is_div, is_div)
    c_div_col = b.const_composite(b.t_vec3, [b.const_f32(0.45), b.const_f32(0.95), b.const_f32(1.0)])
    split_final_rgb = b.emit_res(OP_SELECT, b.t_vec3, is_div3, c_div_col, split_rgb)

    p_clip = b.emit_res(OP_ACCESS_CHAIN, ptr_u_vec4, var_ubo, b.c_i4)
    clip = b.emit_res(OP_LOAD, b.t_vec4, p_clip)
    mode = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, clip, 3)

    is_nrm = b.emit_res(
        OP_LOGICAL_AND,
        b.t_bool,
        b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, mode, c_f05),
        b.emit_res(OP_FORD_LESS_THAN, b.t_bool, mode, c_f15),
    )
    is_dep = b.emit_res(
        OP_LOGICAL_AND,
        b.t_bool,
        b.emit_res(OP_FORD_GREATER_THAN_EQUAL, b.t_bool, mode, c_f15),
        b.emit_res(OP_FORD_LESS_THAN, b.t_bool, mode, c_f25),
    )
    is_nrm3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_nrm, is_nrm, is_nrm)
    is_dep3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, is_dep, is_dep, is_dep)

    rgb1 = b.emit_res(OP_SELECT, b.t_vec3, is_nrm3, nrm_vis, split_final_rgb)
    rgb2 = b.emit_res(OP_SELECT, b.t_vec3, is_dep3, dep_vis, rgb1)

    # ApplyGammaRamp (FUN_101d6a10): only transform when gammaExponent differs from 1.0 (default gamma=5 is exact identity)
    c_geps = b.const_f32(0.005)
    has_gamma = b.emit_res(OP_LOGICAL_AND, b.t_bool,
                           b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, gamma_exp_raw, c_geps),
                           b.emit_res(OP_FORD_GREATER_THAN, b.t_bool,
                                      b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FABS, b.emit_res(OP_FSUB, b.t_f32, gamma_exp_raw, c_f1)),
                                      c_geps))
    has_gamma3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_bvec3, has_gamma, has_gamma, has_gamma)
    gexp3 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec3, gamma_exp_raw, gamma_exp_raw, gamma_exp_raw)
    rgb_clamped = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_FCLAMP, rgb2, c_eps3, c_one3)
    rgb_gamma = b.emit_res(OP_EXT_INST, b.t_vec3, b.glsl_id, GLSL_POW, rgb_clamped, gexp3)
    final_rgb = b.emit_res(OP_SELECT, b.t_vec3, has_gamma3, rgb_gamma, rgb2)

    col_a = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, col, 3)
    out4 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, final_rgb, col_a)
    b.emit(OP_STORE, out_col, out4)
    return b.build()


def build_hud2d_vert() -> list[int]:
    # SRC: Data/materials/sprites/mask.mat:9-14 (position + texcoord0 + texcoord1)
    b = SpvBuilder(exec_model=0)
    c_f0 = b.const_f32(0.0)
    c_f1 = b.const_f32(1.0)

    ptr_in_v2 = b.type_ptr(SC_INPUT, b.t_vec2)
    ptr_in_v4 = b.type_ptr(SC_INPUT, b.t_vec4)
    in_pos = b.global_var(ptr_in_v2, SC_INPUT, True)
    in_uv = b.global_var(ptr_in_v2, SC_INPUT, True)
    in_col = b.global_var(ptr_in_v4, SC_INPUT, True)
    in_mask_uv = b.global_var(ptr_in_v2, SC_INPUT, True)
    b.decorate(in_pos, DEC_LOCATION, 0)
    b.decorate(in_uv, DEC_LOCATION, 1)
    b.decorate(in_col, DEC_LOCATION, 2)
    b.decorate(in_mask_uv, DEC_LOCATION, 3)

    t_per_vert = b.type_struct([b.t_vec4])
    b.decorate(t_per_vert, DEC_BLOCK)
    b.member_decorate(t_per_vert, 0, DEC_BUILTIN, BUILTIN_POSITION)
    ptr_out_pv = b.type_ptr(SC_OUTPUT, t_per_vert)
    ptr_out_v4 = b.type_ptr(SC_OUTPUT, b.t_vec4)
    ptr_out_v2 = b.type_ptr(SC_OUTPUT, b.t_vec2)
    out_pv = b.global_var(ptr_out_pv, SC_OUTPUT, True)
    out_uv = b.global_var(ptr_out_v2, SC_OUTPUT, True)
    out_col = b.global_var(ptr_out_v4, SC_OUTPUT, True)
    out_mask_uv = b.global_var(ptr_out_v2, SC_OUTPUT, True)
    b.decorate(out_uv, DEC_LOCATION, 0)
    b.decorate(out_col, DEC_LOCATION, 1)
    b.decorate(out_mask_uv, DEC_LOCATION, 2)

    p = b.emit_res(OP_LOAD, b.t_vec2, in_pos)
    px = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, p, 0)
    py = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, p, 1)
    gl_pos = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, px, py, c_f0, c_f1)
    p_gl_pos = b.emit_res(OP_ACCESS_CHAIN, ptr_out_v4, out_pv, b.c_i0)
    b.emit(OP_STORE, p_gl_pos, gl_pos)

    uv = b.emit_res(OP_LOAD, b.t_vec2, in_uv)
    col = b.emit_res(OP_LOAD, b.t_vec4, in_col)
    mask_uv = b.emit_res(OP_LOAD, b.t_vec2, in_mask_uv)
    b.emit(OP_STORE, out_uv, uv)
    b.emit(OP_STORE, out_col, col)
    b.emit(OP_STORE, out_mask_uv, mask_uv)
    return b.build()


def build_hud2d_frag() -> list[int]:
    # SRC: Data/materials/sprites/mask.mat:16-42 (TMU0: mul color+alpha; TMU1: color=current, alpha=mul)
    b = SpvBuilder(exec_model=4)

    ptr_in_v2 = b.type_ptr(SC_INPUT, b.t_vec2)
    ptr_in_v4 = b.type_ptr(SC_INPUT, b.t_vec4)
    in_uv = b.global_var(ptr_in_v2, SC_INPUT, True)
    in_col = b.global_var(ptr_in_v4, SC_INPUT, True)
    in_mask_uv = b.global_var(ptr_in_v2, SC_INPUT, True)
    b.decorate(in_uv, DEC_LOCATION, 0)
    b.decorate(in_col, DEC_LOCATION, 1)
    b.decorate(in_mask_uv, DEC_LOCATION, 2)

    ptr_out_v4 = b.type_ptr(SC_OUTPUT, b.t_vec4)
    out_col = b.global_var(ptr_out_v4, SC_OUTPUT, True)
    b.decorate(out_col, DEC_LOCATION, 0)

    t_img = b.type_image_2d()
    t_samp_img = b.type_sampled_image(t_img)
    ptr_samp = b.type_ptr(SC_UNIFORM_CONSTANT, t_samp_img)
    s_tex = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    s_mask = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    b.decorate(s_tex, DEC_DESCRIPTOR_SET, 0)
    b.decorate(s_tex, DEC_BINDING, 0)
    b.decorate(s_mask, DEC_DESCRIPTOR_SET, 0)
    b.decorate(s_mask, DEC_BINDING, 1)

    uv = b.emit_res(OP_LOAD, b.t_vec2, in_uv)
    col = b.emit_res(OP_LOAD, b.t_vec4, in_col)
    mask_uv = b.emit_res(OP_LOAD, b.t_vec2, in_mask_uv)
    tex = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, b.emit_res(OP_LOAD, t_samp_img, s_tex), uv)
    mask = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, b.emit_res(OP_LOAD, t_samp_img, s_mask), mask_uv)
    base = b.emit_res(OP_FMUL, b.t_vec4, tex, col)
    base_rgb = b.emit_res(OP_VECTOR_SHUFFLE, b.t_vec3, base, base, 0, 1, 2)
    base_a = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, base, 3)
    mask_a = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, mask, 3)
    final_a = b.emit_res(OP_FMUL, b.t_f32, base_a, mask_a)
    res = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, base_rgb, final_a)
    b.emit(OP_STORE, out_col, res)
    return b.build()


def format_array(name: str, words: list[int]) -> str:
    lines = [f"inline constexpr uint32_t {name}[] = {{"]
    for i in range(0, len(words), 8):
        chunk = ", ".join(f"0x{w:08X}u" for w in words[i : i + 8])
        lines.append(f"    {chunk},")
    lines.append("};")
    return "\n".join(lines)


def build_shadow_depth_vert() -> list[int]:
    # Etap 11.2: Position-only depth vertex shader (no UV, no FS) for fast Hi-Z opaque shadow rasterization
    # SRC: ChromeEngine2.c:311579-311775 (FUN_10238020/10238280 CShadowMapMgr), docs/re/E11-02-shadow-pipeline-optimization.md §3.1
    b = SpvBuilder(exec_model=0)
    c_f05 = b.const_f32(0.5)
    c_f1 = b.const_f32(1.0)
    c_i27 = b.const_i32(27)

    ptr_in_v3 = b.type_ptr(SC_INPUT, b.t_vec3)
    in_pos = b.global_var(ptr_in_v3, SC_INPUT, True)
    b.decorate(in_pos, DEC_LOCATION, 0)

    t_per_vert = b.type_struct([b.t_vec4])
    b.decorate(t_per_vert, DEC_BLOCK)
    b.member_decorate(t_per_vert, 0, DEC_BUILTIN, BUILTIN_POSITION)
    ptr_out_pv = b.type_ptr(SC_OUTPUT, t_per_vert)
    ptr_out_v4 = b.type_ptr(SC_OUTPUT, b.t_vec4)
    out_pv = b.global_var(ptr_out_pv, SC_OUTPUT, True)

    var_ubo, ptr_u_mat4, _ = b.add_scene_ubo()

    # Minimal 80-byte push constant block matching [0..80) prefix of GpuDrawPushConstants (mat4 model + vec4 material_params)
    t_pc = b.type_struct([b.t_mat4, b.t_vec4])
    b.decorate(t_pc, DEC_BLOCK)
    b.member_decorate(t_pc, 0, DEC_COL_MAJOR)
    b.member_decorate(t_pc, 0, DEC_OFFSET, 0)
    b.member_decorate(t_pc, 0, DEC_MATRIX_STRIDE, 16)
    b.member_decorate(t_pc, 1, DEC_OFFSET, 64)
    ptr_pc = b.type_ptr(SC_PUSH_CONSTANT, t_pc)
    var_pc = b.global_var(ptr_pc, SC_PUSH_CONSTANT)
    ptr_pc_mat4 = b.type_ptr(SC_PUSH_CONSTANT, b.t_mat4)
    ptr_pc_vec4 = b.type_ptr(SC_PUSH_CONSTANT, b.t_vec4)

    p_model = b.emit_res(OP_ACCESS_CHAIN, ptr_pc_mat4, var_pc, b.c_i0)
    m_model = b.emit_res(OP_LOAD, b.t_mat4, p_model)
    p_mp = b.emit_res(OP_ACCESS_CHAIN, ptr_pc_vec4, var_pc, b.c_i1)
    mp = b.emit_res(OP_LOAD, b.t_vec4, p_mp)
    mp_x = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, mp, 0)
    idx_raw = b.emit_res(OP_CONVERT_F_TO_S, b.t_i32, b.emit_res(OP_FADD, b.t_f32, mp_x, c_f05))
    idx_lo = b.emit_res(OP_SELECT, b.t_i32, b.emit_res(OP_SLESS_THAN, b.t_bool, idx_raw, b.c_i0), b.c_i0, idx_raw)
    mat_idx = b.emit_res(OP_SELECT, b.t_i32, b.emit_res(OP_SLESS_THAN, b.t_bool, c_i27, idx_lo), c_i27, idx_lo)

    p_sh_vp = b.emit_res(OP_ACCESS_CHAIN, ptr_u_mat4, var_ubo, b.c_i12, mat_idx)
    m_sh_vp = b.emit_res(OP_LOAD, b.t_mat4, p_sh_vp)

    pos3 = b.emit_res(OP_LOAD, b.t_vec3, in_pos)
    pos4 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, pos3, c_f1)
    world_pos = b.emit_res(OP_MATRIX_TIMES_VECTOR, b.t_vec4, m_model, pos4)
    clip_pos = b.emit_res(OP_MATRIX_TIMES_VECTOR, b.t_vec4, m_sh_vp, world_pos)
    p_gl_pos = b.emit_res(OP_ACCESS_CHAIN, ptr_out_v4, out_pv, b.c_i0)
    b.emit(OP_STORE, p_gl_pos, clip_pos)
    return b.build()


def build_shadow_vert() -> list[int]:
    b = SpvBuilder(exec_model=0)
    c_f05 = b.const_f32(0.5)
    c_f1 = b.const_f32(1.0)
    c_i27 = b.const_i32(27)

    ptr_in_v3 = b.type_ptr(SC_INPUT, b.t_vec3)
    ptr_in_v2 = b.type_ptr(SC_INPUT, b.t_vec2)
    in_pos = b.global_var(ptr_in_v3, SC_INPUT, True)
    in_uv0 = b.global_var(ptr_in_v2, SC_INPUT, True)
    b.decorate(in_pos, DEC_LOCATION, 0)
    b.decorate(in_uv0, DEC_LOCATION, 2)

    t_per_vert = b.type_struct([b.t_vec4])
    b.decorate(t_per_vert, DEC_BLOCK)
    b.member_decorate(t_per_vert, 0, DEC_BUILTIN, BUILTIN_POSITION)
    ptr_out_pv = b.type_ptr(SC_OUTPUT, t_per_vert)
    ptr_out_v4 = b.type_ptr(SC_OUTPUT, b.t_vec4)
    ptr_out_v2 = b.type_ptr(SC_OUTPUT, b.t_vec2)
    out_pv = b.global_var(ptr_out_pv, SC_OUTPUT, True)
    out_uv0 = b.global_var(ptr_out_v2, SC_OUTPUT, True)
    b.decorate(out_uv0, DEC_LOCATION, 0)

    var_ubo, ptr_u_mat4, _ = b.add_scene_ubo()
    var_pc, ptr_pc_mat4, ptr_pc_vec4 = b.add_push_constants()

    p_model = b.emit_res(OP_ACCESS_CHAIN, ptr_pc_mat4, var_pc, b.c_i0)
    m_model = b.emit_res(OP_LOAD, b.t_mat4, p_model)
    # Etap 10.4: pc.material_params.x selects shadow_vp[0..27] (0..3 = CSM cascades, 4+s*6+f = local Spot/Omni face)
    p_mp = b.emit_res(OP_ACCESS_CHAIN, ptr_pc_vec4, var_pc, b.c_i1)
    mp = b.emit_res(OP_LOAD, b.t_vec4, p_mp)
    mp_x = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, mp, 0)
    idx_raw = b.emit_res(OP_CONVERT_F_TO_S, b.t_i32, b.emit_res(OP_FADD, b.t_f32, mp_x, c_f05))
    idx_lo = b.emit_res(OP_SELECT, b.t_i32, b.emit_res(OP_SLESS_THAN, b.t_bool, idx_raw, b.c_i0), b.c_i0, idx_raw)
    mat_idx = b.emit_res(OP_SELECT, b.t_i32, b.emit_res(OP_SLESS_THAN, b.t_bool, c_i27, idx_lo), c_i27, idx_lo)

    p_sh_vp = b.emit_res(OP_ACCESS_CHAIN, ptr_u_mat4, var_ubo, b.c_i12, mat_idx)
    m_sh_vp = b.emit_res(OP_LOAD, b.t_mat4, p_sh_vp)

    pos3 = b.emit_res(OP_LOAD, b.t_vec3, in_pos)
    pos4 = b.emit_res(OP_COMPOSITE_CONSTRUCT, b.t_vec4, pos3, c_f1)
    world_pos = b.emit_res(OP_MATRIX_TIMES_VECTOR, b.t_vec4, m_model, pos4)
    clip_pos = b.emit_res(OP_MATRIX_TIMES_VECTOR, b.t_vec4, m_sh_vp, world_pos)
    p_gl_pos = b.emit_res(OP_ACCESS_CHAIN, ptr_out_v4, out_pv, b.c_i0)
    b.emit(OP_STORE, p_gl_pos, clip_pos)
    b.emit(OP_STORE, out_uv0, b.emit_res(OP_LOAD, b.t_vec2, in_uv0))
    return b.build()


def build_shadow_frag() -> list[int]:
    b = SpvBuilder(exec_model=4)
    c_f05 = b.const_f32(0.5)
    c_f15 = b.const_f32(1.5)
    c_f25 = b.const_f32(2.5)
    c_f35 = b.const_f32(3.5)
    c_f45 = b.const_f32(4.5)
    c_f55 = b.const_f32(5.5)
    c_aeps = b.const_f32(0.004)

    ptr_in_v2 = b.type_ptr(SC_INPUT, b.t_vec2)
    in_uv0 = b.global_var(ptr_in_v2, SC_INPUT, True)
    b.decorate(in_uv0, DEC_LOCATION, 0)

    var_pc, _, ptr_pc_vec4 = b.add_push_constants()

    t_img = b.type_image_2d()
    t_samp_img = b.type_sampled_image(t_img)
    ptr_samp = b.type_ptr(SC_UNIFORM_CONSTANT, t_samp_img)
    s_albedo = b.global_var(ptr_samp, SC_UNIFORM_CONSTANT)
    b.decorate(s_albedo, DEC_DESCRIPTOR_SET, 1)
    b.decorate(s_albedo, DEC_BINDING, 0)

    uv0 = b.emit_res(OP_LOAD, b.t_vec2, in_uv0)
    albedo = b.emit_res(OP_IMAGE_SAMPLE_IMPLICIT_LOD, b.t_vec4, b.emit_res(OP_LOAD, t_samp_img, s_albedo), uv0)
    albedo_a = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, albedo, 3)

    p_sp = b.emit_res(OP_ACCESS_CHAIN, ptr_pc_vec4, var_pc, b.c_i2)
    sp = b.emit_res(OP_LOAD, b.t_vec4, p_sp)
    sp_aop = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, sp, 0)
    sp_aref = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, sp, 1)

    p_tint = b.emit_res(OP_ACCESS_CHAIN, ptr_pc_vec4, var_pc, b.c_i3)
    tint = b.emit_res(OP_LOAD, b.t_vec4, p_tint)
    tint_a = b.emit_res(OP_COMPOSITE_EXTRACT, b.t_f32, tint, 3)
    eff_a = b.emit_res(OP_FMUL, b.t_f32, albedo_a, tint_a)

    a_gt = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, eff_a, sp_aref)
    a_ge = b.emit_res(OP_FORD_GREATER_THAN_EQUAL, b.t_bool, eff_a, sp_aref)
    a_lt = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, eff_a, sp_aref)
    a_le = b.emit_res(OP_FORD_LESS_THAN_EQUAL, b.t_bool, eff_a, sp_aref)
    a_diff = b.emit_res(OP_EXT_INST, b.t_f32, b.glsl_id, GLSL_FABS, b.emit_res(OP_FSUB, b.t_f32, eff_a, sp_aref))
    a_eq = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, a_diff, c_aeps)
    a_ne = b.emit_res(OP_LOGICAL_NOT, b.t_bool, a_eq)

    has_atest = b.emit_res(OP_FORD_GREATER_THAN, b.t_bool, sp_aop, c_f05)
    is_op1 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, sp_aop, c_f15)
    is_op2 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, sp_aop, c_f25)
    is_op3 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, sp_aop, c_f35)
    is_op4 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, sp_aop, c_f45)
    is_op5 = b.emit_res(OP_FORD_LESS_THAN, b.t_bool, sp_aop, c_f55)

    p56 = b.emit_res(OP_SELECT, b.t_bool, is_op5, a_eq, a_ne)
    p46 = b.emit_res(OP_SELECT, b.t_bool, is_op4, a_le, p56)
    p36 = b.emit_res(OP_SELECT, b.t_bool, is_op3, a_lt, p46)
    p26 = b.emit_res(OP_SELECT, b.t_bool, is_op2, a_ge, p36)
    a_pass = b.emit_res(OP_SELECT, b.t_bool, is_op1, a_gt, p26)
    a_fail = b.emit_res(OP_LOGICAL_NOT, b.t_bool, a_pass)
    do_kill = b.emit_res(OP_LOGICAL_AND, b.t_bool, has_atest, a_fail)

    kill_lbl = b.alloc()
    merge_lbl = b.alloc()
    b.emit(OP_SELECTION_MERGE, merge_lbl, 0)
    b.emit(OP_BRANCH_CONDITIONAL, do_kill, kill_lbl, merge_lbl)
    b.emit(OP_LABEL, kill_lbl)
    b.emit(OP_KILL)
    b.emit(OP_LABEL, merge_lbl)
    return b.build()


def main():
    shaders = [
        ("kScene3dVertSpv", build_scene3d_vert()),
        ("kScene3dFragSpv", build_scene3d_frag()),
        ("kShadowDepthVertSpv", build_shadow_depth_vert()),
        ("kShadowVertSpv", build_shadow_vert()),
        ("kShadowFragSpv", build_shadow_frag()),
        ("kGtaoSsgiFragSpv", build_gtao_ssgi_frag()),
        ("kGtaoSsgiBlurFragSpv", build_gtao_ssgi_blur_frag()),
        ("kBloomBrightFragSpv", build_bloom_bright_frag()),
        ("kBloomDownFragSpv", build_bloom_down_frag()),
        ("kBloomUpFragSpv", build_bloom_up_frag()),
        ("kCompositeVertSpv", build_composite_vert()),
        ("kCompositeFragSpv", build_composite_frag()),
        ("kHud2dVertSpv", build_hud2d_vert()),
        ("kHud2dFragSpv", build_hud2d_frag()),
    ]
    out_path = pathlib.Path(__file__).resolve().parent.parent / "src" / "renderer" / "vulkan_shaders_spv.h"
    parts = [
        "#pragma once",
        "// Auto-generated by scripts/build_shaders_spv.py from shaders/*.vert & shaders/*.frag",
        "#include <cstdint>",
        "",
        "namespace chrome::renderer::shaders {",
        "",
    ]
    for name, words in shaders:
        parts.append(format_array(name, words))
        parts.append("")
    parts.append("} // namespace chrome::renderer::shaders")
    parts.append("")
    out_path.write_text("\n".join(parts), encoding="utf-8")
    print(f"Generated {out_path} ({sum(len(w) * 4 for _, w in shaders)} bytes across {len(shaders)} SPIR-V modules)")


if __name__ == "__main__":
    main()
