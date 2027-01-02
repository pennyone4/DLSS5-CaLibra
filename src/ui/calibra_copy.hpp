#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace calibra::ui::copy {
namespace person {
struct RuntimeNotice {
  const char* why;
  const char* lead;
  const char* note;
};

inline constexpr char NOTICE_TITLE[] = "人物画质暂不可用";
inline constexpr char NO_DEPTH[] = "当前画面无法读取深度图";
inline constexpr char BUILD_FAILED[] = "人物识别初始化失败";
inline constexpr RuntimeNotice RAY_RECONSTRUCTION{
    "关闭光线重建后即可使用",
    "当前开启了光线重建，画面不含角色编号",
    "关闭游戏内光线重建后，人物画质会自动恢复，下方皮肤结构仍可调",
};
inline constexpr RuntimeNotice MISSING_STENCIL{
    "当前画面不含角色编号",
    "当前画面深度不含角色编号",
    "如使用了第三方超分工具，关闭后再试，下方皮肤结构仍可调",
};
inline constexpr RuntimeNotice UNREADABLE_DEPTH{
    NO_DEPTH, NO_DEPTH, "请检查超分插件设置，恢复后人物画质会自动可用",
};
inline constexpr RuntimeNotice FAILED{
    BUILD_FAILED, BUILD_FAILED, "请点上方关闭再重新开启，或重启游戏后重试",
};
inline constexpr char IDLE_RR_ACTION[] = "关闭游戏内光线重建后，即可开始点选适配";
inline constexpr char IDLE_RR_NOTE[] = "或者直接调下面的皮肤结构";
inline constexpr char IDLE_MISSING_STENCIL[] = "当前画面不含角色编号，暂不支持点选";
inline constexpr char IDLE_UNREADABLE_DEPTH[] = "当前画面无法读取深度图，暂不支持点选";
inline constexpr char IDLE_DEPTH_ACTION[] = "如使用了第三方超分工具，关闭后再试";
inline constexpr char IDLE_DEPTH_NOTE[] = "也可以直接调下面的皮肤结构";
inline constexpr char PICK_TIP_RR[] = "光线重建下无角色编号，关闭后再试";
inline constexpr char PICK_TIP_MISSING_STENCIL[] = "当前画面无角色编号，选不了";

}  // namespace person

inline constexpr size_t TAB_COUNT = 7u;
inline constexpr size_t VERTICAL_TAB_COUNT = 6u;

inline constexpr std::string_view STARTUP_TOAST_PREFIX = "按";
inline constexpr std::string_view STARTUP_TOAST_SUFFIX = "开启 DLSS 5 面板";
inline constexpr std::string_view PANEL_KEY_CONFLICT_TIP = "当前与 ReShade 菜单键相同，将由 ReShade 优先响应，请改绑其他按键";

inline constexpr std::array<std::string_view, TAB_COUNT> TAB_NAMES{
    "核心画质",
    "多层叠加",
    "光影调度",
    "人物护脸",
    "色彩曝光",
    "管线路由",
    "系统设置",
};

inline constexpr std::array<std::string_view, VERTICAL_TAB_COUNT> VERTICAL_TAB_NAMES{
    "核心画质",
    "光影调度",
    "人物画质",
    "色彩曝光",
    "管线路由",
    "系统设置",
};

inline constexpr std::array<std::string_view, 6> PIPELINE_NODE_NAMES{
    "场景",
    "光追",
    "超分",
    "后处理",
    "插帧",
    "显示",
};

struct SettingCopy {
  std::string_view key;
  std::string_view label;
  std::string_view tip_line1;
  std::string_view tip_line2;
};

struct OptionTip {
  std::string_view label;
  std::string_view tip_line1;
  std::string_view tip_line2;
};

struct ModalCopy {
  std::string_view title;
  std::string_view body;
  std::string_view cancel_label;
  std::string_view confirm_label;
};

inline constexpr auto SETTING_COPIES = std::to_array<SettingCopy>({
    {"Enabled", "总开关", "开启或关闭神经渲染画质增强", "关闭后零开销直通"},
    {"TopIntensity", "神经强度速调环", "快速调节第 1 层神经渲染整体增强力度", "与核心画质页的神经强度实时同步"},
    {"SplitCompare", "分屏对比", "同屏实时比对原始画面与增强效果", "开启后自动淡化面板便于看清画面，关闭即可复原"},
    {"DefaultsView", "对比原厂默认", "临时预览 CaLibra 出厂默认画质（只读）", "不会覆盖或丢失您当前的个人配置"},
    {"DockCollapsed", "收起底栏", "左键折叠底栏，右键钉住极简状态透传游玩", "钉住后仅保留开关状态与节流帧率，按 F8 唤醒"},
    {"DockExpanded", "展开底栏", "左键展开底栏，右键钉住极简状态透传游玩", "钉住后仅保留开关状态与节流帧率，按 F8 唤醒"},
    {"SwapSide", "切换停靠边", "切换面板左 / 右停靠位置", "默认停靠在画面右侧，可一键移至左侧避让界面"},
    {"PinPanel", "钉住胶囊", "钉住为顶部极简帧率胶囊（透传游玩）", "收起侧栏仅保留开关状态与帧率，按 F8 随时展开"},
    {"RowReset", "复位该项", "点击复位此项为默认值", "也可随时右键滑轨快速复位"},
    {"OpenReshade", "打开 ReShade", "打开 ReShade 完整设置菜单", "默认使用 ReShade 原生 Home 键呼出"},
    {"ResetCurrentPage", "复位本页", "将当前页面的全部参数一键恢复为默认值", ""},
    {"ResetCurrentLayer", "复位当前层", "将当前叠层的全部参数一键恢复为默认值", ""},
    {"RsSplitCompare", "分屏对比", "同屏实时比对原始画面与增强效果", "开启后自动淡化面板便于看清画面，关闭即可复原"},
    {"RsPopHome", "悬浮面板", "切换至底部 F8 独立悬浮面板", "可一键切出底部悬浮条并自动关闭 ReShade 菜单"},
    {"RsPassStrip", "叠层选择", "选择要编辑的叠加层，或增减总层数", "点击数字切换目标层，点减号或加号增减（最多 10 层）"},

    {"Intensity", "神经强度", "控制神经渲染改变画面的总力度", "0 原画直通，100 满额增强"},
    {"LocalStructure", "画面结构", "控制建筑、植被与器物的纹理细节量", "调低更温润柔和，调高材质更锐利"},
    {"LocalTone", "光影层次", "控制局部明暗反差与立体光影感", "调低减轻浓重阴影，调高增强纵深"},
    {"SkinStructure", "皮肤结构", "单独控制角色面部与皮肤细节重绘量", "调低可让人物肤质更柔和干净"},
    {"Clarity", "纹理锐度", "增强原画的细纹理，让衣料、石面和草叶更清晰", "0% 为关闭，推荐 50%，不改变光影明暗"},
    {"ShadowHold", "重构光影算法", "收回被过度提亮的阴影，让暗部更沉实、光影更立体", "光影总强度高于 100% 时生效，关闭则保留偏淡的阴影"},
    {"Style", "画面风格", "切换模型内置的三套审美调校权重", "观感因游戏美术而异，独立于下方渲染模型"},
    {"StyleCFresh", "风格 C 记忆", "选择风格 C 怎样使用跨帧记忆（全局作用于所有风格 C 叠层）", "默认自适应，仅在 D3D12 超分前/超分后生效"},
    {"Source", "介入阶段", "选择第 1 层神经渲染在管线中的介入点", "推荐超分后，兼顾高清画质与纯净无损界面"},
    {"PreUpscale", "介入阶段", "选择第 1 层神经渲染在管线中的介入点", "推荐超分后，兼顾高清画质与纯净无损界面"},
    {"Preset", "渲染模型", "切换全精度经典大模型与新一代轻量 FP8", "轻量 FP8 显存占用更低、帧率更高"},
    {"ResolutionMode", "工作分辨率", "设定神经渲染内部工作分辨率比例", "降低档位可大幅提帧，选“自定比例”可拖动自定义滑块"},
    {"ResolutionScale", "自定比例", "自定义内部工作分辨率百分比", "拖动仅预览读数，松开鼠标后一次性重建生效"},
    {"Upsampling", "升采样方式", "工作分辨率低于 100% 时还原至全尺寸的算法", "边缘感知防跨物体边缘渗色，经典双线性略省开销"},

    {"PassCount", "叠层", "增减神经渲染串联运行的层数（最多 10 层）", "每多开一层会相应增加一倍神经推理开销"},
    {"PassFollowPass1", "沿用首层画质", "直接复用首层的四项主控与画面风格", "关闭后可为当前叠层单独定制"},
    {"PassIntensity", "神经强度", "独立控制当前叠层的画质主控与风格", "仅在关闭沿用首层画质后开放调节"},
    {"PassLocalStructure", "画面结构", "独立控制当前叠层的画质主控与风格", "仅在关闭沿用首层画质后开放调节"},
    {"PassLocalTone", "光影层次", "独立控制当前叠层的画质主控与风格", "仅在关闭沿用首层画质后开放调节"},
    {"PassSkinStructure", "皮肤结构", "独立控制当前叠层的画质主控与风格", "仅在关闭沿用首层画质后开放调节"},
    {"PassStyle", "画面风格", "独立控制当前叠层的画质主控与风格", "仅在关闭沿用首层画质后开放调节"},
    {"PassStage", "介入阶段", "设定当前叠层在管线中的运行位置", "遵循单向推进，不可早于上一层所在阶段"},
    {"PassPreset", "渲染模型", "为当前叠层单独指定运行的渲染模型", "后续叠层推荐选轻量 FP8 节省耗时"},
    {"LaterLayerTier", "叠层分辨率", "第 2 层起按首层尺寸的多少计算，细节跟随上一层", "所有后续层共用，首层分辨率越高省得越多"},
    {"PassAutoMask", "本层角色识别", "为当前叠层启用 NGX 内置角色识别", "关闭沿用首层画质后可独立开关"},
    {"PassTransferStrength", "本层亮度传递比", "控制当前叠层向下一层传递的明暗比例", "设为 0% 时本层仅传递色彩变化"},
    {"PassColorStrength", "本层色彩传递比", "控制当前叠层向下一层传递的色彩比例", "设为 0% 时本层只叠光影纹理不叠饱和度"},
    {"ResolutionAfterDlss", "本阶段工作分辨率", "为拆分到超分后阶段的叠层组设定工作分辨率", "仅在叠层跨越到新管线阶段时显示"},
    {"ResolutionScaleAfterDlss", "本阶段自定比例", "自定义超分后阶段组的工作分辨率比例", "拖动仅预览读数，松开鼠标后一次性重建生效"},
    {"ResolutionPresent", "本阶段工作分辨率", "为拆分到插帧前/最终帧阶段的叠层组设定工作分辨率", "仅在叠层跨越到新管线阶段时显示"},
    {"ResolutionScalePresent", "本阶段自定比例", "自定义插帧前/最终帧阶段组的工作分辨率比例", "拖动仅预览读数，松开鼠标后一次性重建生效"},
    {"KeepFacesAfterDlss", "本阶段同步护脸", "在超分后拆分阶段组同步运行人物护脸", "仅在全局人物护脸开启且跨阶段拆分时显示"},
    {"KeepFacesPresent", "本阶段同步护脸", "在插帧前/最终帧拆分阶段组同步运行人物护脸", "仅在全局人物护脸开启且跨阶段拆分时显示"},

    {"ShapeResult", "启用光影调度", "开启后置频域光影、分区色调、去光晕与防闪烁", "默认开启，关闭即全部停用并零开销直通"},
    {"EditStrength", "光影总强度", "同比例缩放本页全部明暗与色彩变化", "100% 原始幅度，最高可拖至 300%，0% 归零"},
    {"Shadows", "暗部", "单独调节画面暗部与阴影区增强权重", "低于 100% 防死黑，高于 100% 强层次"},
    {"Midtones", "中间调", "单独调节画面主体中间调的增强权重", "低于 100% 更平缓，高于 100% 更扎实"},
    {"Highlights", "高光", "单独调节天空与金属反光等亮部权重", "高光刺眼时调低，追求通透感可调高"},
    {"Brighten", "提亮倾向", "控制画面被提亮部分的保留比例", "背光偏曝发飘时调低，偏闷时调高"},
    {"Darken", "压暗倾向", "控制画面被压暗与深阴影的保留比例", "调低可减轻暗部沉重与亮边暗环"},
    {"ResultColor", "色彩浓度", "调节神经渲染带来的色彩饱和度变化", "0% 锁住原图饱和度，调高更鲜润"},
    {"HueShift", "色相偏移", "控制神经渲染对冷暖色相旋转的保留量", "0% 锁住原画色相不偏色，100% 默认保留"},
    {"LargeScaleTone", "大尺度光影", "独立缩放低频大块面光影，不伤微细纹理", "与细节光影配对，单独控制宏观明暗氛围"},
    {"FineDetail", "细节光影", "独立缩放微细纹理锐度，不动大光影", "调高凸显材质颗粒，调低柔化噪点"},
    {"DetailRadius", "细节分界半径", "界定大尺度光影与细节光影的分界尺寸", "同时决定光晕抑制的检测范围（默认 2.0%）"},
    {"HaloSuppression", "光晕抑制", "消除亮天空与暗物体交界处的假暗环", "树枝或屋檐边缘泛黑圈时适当调高"},
    {"MaxBrighten", "提亮上限", "软性限制单像素最大额外提亮档数", "0.0 档不设限，局部高光刺眼可设 1–2 档"},
    {"MaxDarken", "压暗上限", "软性限制单像素最大额外压暗档数", "0.0 档不设限，防止暗角或眼窝压成死黑"},
    {"MaxColorChange", "色度上限", "软性限制单像素允许偏移的最大色度值", "0.00 不设限，霓虹或火焰过饱和时可收紧"},
    {"Stabilize", "防闪烁", "沿运动矢量跨帧平滑光影，抑制镜头移动闪烁", "默认开启，风格 C 选自适应或每帧从零时请保持开启"},
    {"StabilizeMs", "稳定时长", "设定防闪烁的跨帧平滑时间常数", "数值越大越抗闪烁，越小光影跟手越快"},
    {"StabilizeDetail", "同步稳定细节", "开启稳定时连同高频微纹理一起平滑", "细密草丛闪烁时开启，关闭保留即时锐度"},

    {"PersonMask", "启用", "角色从头到脚按同一套设置处理", "默认关闭，关闭时零开销"},
    {"PersonShow", "显示范围", "将认到的人物染成品红色，用来检查范围", "看完关闭即可恢复正常画面"},
    {"PersonPlan", "效果方案", "一键切换人物观感，相关滑杆同步变化", "手动调过滑杆后三档都不点亮"},
    {"PersonAmount", "人物强度", "控制神经渲染作用在人物身上的总力度", "0% 人物保持游戏原画，背景照常增强"},
    {"PersonBackAmount", "背景强度", "控制神经渲染作用在人物以外的总力度", "0% 只增强人物，背景保持游戏原画"},
    {"PersonDetail", "人物细节", "控制皮肤、头发和衣物的细节重绘量", "0% 不重绘，二次元角色推荐保持较低"},
    {"PersonLight", "人物光影", "控制人物身上的光影重绘量", "调低更平整，调高立体感更强"},
    {"PersonKeepLight", "保留亮度", "让人物整体亮度回到游戏原样", "人物发暗时调高，0% 完全交给神经渲染"},
    {"PersonKeepColor", "保留原色", "让人物颜色回到游戏原样", "肤色偏黄或偏冷时调高"},
    {"PersonBright", "人物亮度", "单独提亮或压暗整个人物", "默认 0%，背光看不清人时可小幅调高"},
    {"KeepFaces", "启用人物护脸", "保留角色柔和环境光影，锁住五官不被重绘", "开启后会额外运行一次护脸参考网络"},
    {"ShowFaceMask", "显示保护遮罩", "将识别出的护脸区域染成品红色辅助调参", "调准右侧遮罩范围后关闭即可恢复正常画面"},
    {"FaceProtection", "面部细节重绘", "控制角色面部区域参与神经纹理重绘的比例", "0% 完全锁住游戏原脸，调高逐步增加面部重绘"},
    {"LightingScale", "光照尺度", "界定角色脸上多大范围算作环境光影", "越大越只留柔和全局光，越小面部阴影越强"},
    {"FaceLightingDensity", "光照恢复密度", "恢复环境光所需的最小人脸覆盖密度", "高光留亮斑时调高，脸缘光影发虚时调低"},
    {"FaceFillSkin", "自动填补肤色区域", "按相近肤色向外补全阴影中的皮肤区", "遮罩预览中若浅色衣物被染红可关闭"},
    {"FaceFillRadius", "肤色填补半径", "设定按肤色向外补全阴影皮肤的最大距离", "侧脸阴影未盖住时调高，溢到背景时调低"},
    {"FaceFillTolerance", "肤色填补容差", "设定判定为同种肤色的色差宽容度", "暗处皮肤漏选时调高，衣物或头发染红时调低"},
    {"AutoMask", "内置角色识别", "启用 NGX 底层自带的角色与皮肤识别", "关掉后，下面的皮肤结构也会停用"},
    {"PersonAgain", "本游戏已适配", "已记下本游戏的人物范围", "有漏选或圈错的，点重新点选来改"},
    {"PersonCancel", "清除适配", "清空本游戏适配记录，回到未适配状态", "游戏用不了或配错了就点它"},
    {"FaceMaskThreshold", "遮罩起点", "过滤细微噪点、判定护脸区的起点", "背景有红噪点调高，脸部漏染调低"},
    {"FaceMaskFull", "遮罩满点", "像素达到满额护脸权重的差异上限", "脸部成斑块调低，头发衣领染红调高"},
    {"FaceMaskStrength", "遮罩强度", "整体放大或收敛护脸遮罩的覆盖强度", "脸部中间有破洞调高，外溢过宽调低"},
    {"FaceMaskSoftness", "边缘柔和度", "柔化护脸遮罩边缘，消除斑驳与闪烁", "碎块跳动时调高，外溢到背景时调低"},
    {"FaceEdgeFalloff", "轮廓光过渡", "控制人物外轮廓处环境光回落宽度", "外沿泛亮晕调低，边缘出现暗线调高"},
    {"FaceSpeckSize", "滤除高光噪点", "滤除盔甲或水面细小高光误触发的护脸点", "设为 0 关闭；默认 2 px 兼顾去噪与保留眼神光"},

    {"Encoding", "色彩编码", "指定画面色彩空间与光电传递曲线", "默认自动适配 sRGB、HDR10 与 scRGB，并实时显示检出结果"},
    {"SourcePrimaries", "源色域", "指定 HDR 或线性画面的三原色色域", "默认自动（HDR10 用 BT.2020，其余 BT.709）"},
    {"DiffuseWhiteNits", "漫反射白点", "设定 HDR 画面漫反射纸白尼特亮度", "最左端自动匹配，调高预留更多高光余量"},
    {"LinearUnitNits", "线性基准亮度", "设定线性或 scRGB 画面中 1.0 代表的尼特值", "最左端 0 为自动（线性 100 / scRGB 80 nit）"},
    {"TransferStrength", "亮度传递比", "控制神经明暗变化传递到最终画面的比例", "设为 0% 时仅保留色彩变化"},
    {"ColorStrength", "色彩传递比", "控制神经色彩变化传递到最终画面的比例", "设为 0% 时只保留光影立体感，不动原图色彩"},
    {"NeuralTransfer", "HDR 传递方式", "选择神经渲染变化量还原回 HDR 高光的方式", "有界比值更稳妥，一致性模式高光爆发力更强"},
    {"InputExposure", "输入曝光来源", "选择送入网络前的场景曝光参考来源", "推荐自动混合，兼顾游戏原味与异常回退"},
    {"AutoExposureMode", "自动曝光", "选择自动模式下如何使用游戏原生曝光", "推荐保持混合以兼容异常曝光；切换仅使用游戏曝光"},
    {"AutoExposureBlend", "测光混合比", "调节游戏曝光与独立测光的混合权重", "0% 纯跟游戏曝光，100% 纯用独立测光"},
    {"ExposureAdapt", "明暗过渡响应", "控制进出明暗场景时测光的跟随方式", "平滑适应按下方明暗速度自然过渡，防骤亮骤暗"},
    {"AdaptBrighterStops", "明场适应速度", "从暗处走向明亮场景时的曝光适应速度", "数值越大跟得越快（默认 2.0 档/秒）"},
    {"AdaptDarkerStops", "暗场适应速度", "从亮处进入昏暗场景时的曝光适应速度", "数值越小越贴合人眼慢暗适应（默认 0.7 档/秒）"},
    {"ChromaClamp", "色度通道限幅", "限制单色通道偏离亮度变化的幅度", "0.0 档关闭；极端霓虹边缘溢色时可设 0.5–1.5 档"},
    {"NearBlackGuard", "近黑防溢色保护", "在极暗近黑区渐隐色度，防暗部泛绿斑彩噪", ""},

    {"PipelineDiagram", "管线路由示意图", "渲染管线介入位置直观示意", "请点击下方四档分段器切换介入阶段"},
    {"MotionVectors", "运动矢量来源", "选择时域网络与防闪烁的运动矢量源", "推荐 DLSS，优先原生矢量并在需要时自动回退"},
    {"BeforeFGMotion", "插帧前冲突矢量", "当选了光流矢量又在插帧前运行时的替代方案", "因光流在插帧后才生成，插帧前需改选 DLSS 或无矢量"},
    {"PresentWithFrameGen", "插帧呈现策略", "设定开启帧生成时呈现阶段叠层的介入时机", "强烈推荐插帧前，避免重算生成帧导致掉帧"},
    {"UICorrection", "HUD 修正", "在插帧前利用无 HUD 缓冲保护界面文字", "仅在插帧前且游戏提供无 HUD 图与透明标记时生效"},
    {"HideHudless", "隐藏未用无 HUD 图", "未使用无 HUD 修正时对插帧隐藏旧缓冲", "默认开启防画面果冻抖动，仅在 HUD 异常时关闭"},
    {"VulkanNr", "Vulkan 路径", "选择 64 位 Vulkan 游戏的底层执行后端", "非 64 位 Vulkan 游戏下此项自动置灰"},
    {"Mask", "外部蒙版接入", "接入外部 ReShade 蒙版着色器（CALIBRA_MASK）", "未启用外部蒙版着色器时自动零开销旁路"},
    {"MotionScaleX", "水平矢量缩放", "手动缩放或翻转水平运动矢量（默认 1.00）", "仅在第三方光流水平方向反了时设为 -1.00"},
    {"MotionScaleY", "垂直矢量缩放", "手动缩放或翻转垂直运动矢量（默认 1.00）", "仅在第三方光流垂直方向反了时设为 -1.00"},
    {"AllowCrossQueuePasses", "DX12 跨队列拆分", "允许 DX12 在不同 GPU 队列间跨阶段拆分叠层", "实验性选项，可能折损帧率，开启前需二次确认"},

    {"UiPalette", "界面配色", "切换面板整体配色主题", "底盘、卡片与点缀色同步联动"},
    {"TopIslandPos", "顶岛位置", "设置顶部悬浮岛在屏幕顶部的停靠位置", "若游戏顶部中央有罗盘或血条，可切至左上或右上避让"},
    {"PanelSide", "面板停靠边", "切换面板左 / 右停靠位置", "默认停靠在画面右侧，可一键移至左侧避让界面"},
    {"PanelKey", "面板呼出热键", "呼出或收起独立面板的快捷键（默认 F8）", "点击后按键修改，右键恢复默认，与 ReShade 菜单键独立"},
    {"EnableKey", "效果开关热键", "无需开面板盲按开关增强效果的快捷键", "左键点击录制新键，右键点击清除绑定"},
    {"RestoreAllDefaults", "恢复全部默认", "将所有画质调参、热键与界面选项一次性还原为出厂默认值", "点击后需二次确认防止误触"},
    {"NgxHooks", "NGX 挂钩模式", "控制启动时是否挂钩游戏 NGX 超分接口", "安全关闭后仅保留最终帧阶段，重启游戏生效"},
    {"ForeignNr", "同场冲突策略", "检测到其他 DLSS-NR 工具同场运行时的策略", "自动礼让可防止双重叠加过曝或冲突崩溃"},
    {"SnippetPath", "运行时路径", "指定自定义 nvngx_dlssnr.dll 文件路径", "留空默认读取插件旁 CaLibra 目录，重启生效"},
    {"UseD3D9Ex", "Direct3D 9Ex 加速", "在老 Direct3D 9 游戏中启用 GPU 共享纹理加速", "重启游戏生效；若游戏不兼容会自动熔断关闭"},
    {"VramCheck", "显存保护策略", "设定显存吃紧时自动让出显存的保护灵敏度", "防止高分辨率切地图时爆显存严重掉帧"},
    {"BudgetMarginMB", "显存预留余量", "始终为游戏强制预留的安全空闲显存空间", "最左端 0 代表自动预留 512 MiB"},
    {"GraceSeconds", "显存保留宽限期", "关闭总开关后延迟释放显存的缓冲秒数", "方便按键快速开关对比原画而不反复重读模型"},
    {"AutoResume", "显存释放后自动恢复", "因显存吃紧暂停后，待显存宽裕时自动恢复", ""},
    {"AutoRetry", "异常断开自动重试", "连接中断后按 1–30 秒退避间隔自动重连", ""},
    {"StateRestore", "计算状态恢复", "设定帧内运行后还原游戏计算管线状态的深度", "默认完整重放最稳妥，最小模式仅还原堆与根签名"},
    {"LogLevel", "日志级别", "设定写入 ReShade.log 的日志详细程度", "默认信息档即可满足日常记录，排障时可切调试"},
});

// Keys preserved in SettingsSchema() solely for INI compatibility / diagnostics and hidden in the R24 UI.
[[nodiscard]] constexpr bool IsUiHiddenKey(std::string_view key) noexcept {
  return key == "MaskBlendMode" || key == "ChainedHistory" || key == "ShowNvIndicator" || key == "Language" ||
         key == "DLSSQualityMode" || key == "DLSSPresetDLAA" || key == "DLSSPresetUltraQuality" ||
         key == "DLSSPresetQuality" || key == "DLSSPresetBalanced" || key == "DLSSPresetPerformance" ||
         key == "DLSSPresetUltraPerformance" || key == "DLSSAutoExposure" || key == "PedestalRemoval" ||
         key == "DepthDirection" || key == "GlobalTone" || key == "Performance" || key == "AdjustVulkanDevices" ||
         key == "AdjustVulkanDevicesForNgx" || key == "VulkanNativeNr" || key == "DiagnosticRemoveDevice" ||
         key == "StartupSafetyLatches" || key == "DlssPlacementBlocked" || key == "ConfigVersion" ||
         key == "PersonIds" || key == "PersonTable";
}

[[nodiscard]] constexpr std::span<const SettingCopy> AllCopyEntries() noexcept {
  return SETTING_COPIES;
}

[[nodiscard]] constexpr const SettingCopy* FindCopy(std::string_view key) noexcept {
  for (const auto& entry : SETTING_COPIES) {
    if (entry.key == key) return &entry;
  }
  // Map per-pass schema keys Pass{2..10}<Field> -> Pass<Field> (e.g. Pass4LocalStructure -> PassLocalStructure).
  if (key.starts_with("Pass") && key.size() >= 6u) {
    size_t pos = 4u;
    if (key[pos] >= '2' && key[pos] <= '9') {
      ++pos;
    } else if (key.size() >= 7u && key[pos] == '1' && key[pos + 1u] == '0') {
      pos += 2u;
    } else {
      return nullptr;
    }
    const std::string_view suffix = key.substr(pos);
    for (const auto& entry : SETTING_COPIES) {
      if (entry.key.starts_with("Pass") && entry.key.size() == 4u + suffix.size() && entry.key.substr(4u) == suffix) {
        return &entry;
      }
    }
  }
  return nullptr;
}

inline constexpr std::array<std::string_view, 3> PERSON_PLANS{"原貌", "均衡", "光影"};
inline constexpr std::array<OptionTip, 3> PERSON_PLAN_TIPS{{
    {"原貌", "不改人物细节，亮度和颜色保持游戏原样", "默认，最接近原角色"},
    {"均衡", "细节、亮度和颜色各保留一半", "想要一点质感又不走样时选"},
    {"光影", "重绘大部分细节，亮度和颜色只留四分之一", "三档里光影最浓，有些风格下人物会偏暗"},
}};

inline constexpr std::array<OptionTip, 4> STAGE_OPT_TIPS{{
    {"超分前", "在 DLSS 放大前的低分辨率原图上运行", "显卡开销最低，但细节受原图分辨率限制"},
    {"超分后", "在 DLSS 放大后、绘制界面与插帧前运行", "推荐首选：高清锐利、带原生矢量且不污染字幕"},
    {"插帧前", "在后处理完成后、帧生成插帧前运行", "只算真实帧不重算生成帧，可配 HUD 修正护文字"},
    {"最终帧", "在界面与插帧全部合成后的最终画面上运行", "兼容无 DLSS 游戏，但会处理字幕且插帧下开销翻倍"},
}};
inline constexpr OptionTip PASS_STAGE_SAME_TIP{"跟随上层", "与上一层保持在同一管线阶段连续运行", "不产生跨阶段拆分开销"};

inline constexpr std::array<OptionTip, 2> PRESET_OPT_TIPS{{
    {"经典模型", "初代全精度大模型，纹理厚重感强", "显存占用与单帧推理耗时相对较高"},
    {"轻量 FP8", "新一代 FP8 量化加速模型（需 NR 310.9+）", "大幅降低显存与帧耗时，适合 4K 或多层叠加"},
}};
inline constexpr std::array<OptionTip, 3> PASS_PRESET_OPT_TIPS{{
    {"跟随首层", "直接沿用第 1 层所选的渲染模型", ""},
    {"经典模型", "初代全精度大模型，纹理厚重感强", "显存占用与单帧推理耗时相对较高"},
    {"轻量 FP8", "新一代 FP8 量化加速模型（需 NR 310.9+）", "大幅降低显存与帧耗时，适合高层叠加"},
}};
inline constexpr std::array<OptionTip, 2> PASS_PRESET_VERTICAL_OPT_TIPS{{
    {"经典模型", "初代全精度大模型，纹理厚重感强（默认自动同步首层）", "显存占用与单帧推理耗时相对较高"},
    {"轻量 FP8", "新一代 FP8 量化加速模型（默认自动同步首层，需 NR 310.9+）", "大幅降低显存与帧耗时，适合高层叠加"},
}};

inline constexpr std::array<OptionTip, 4> INPUT_EXPOSURE_OPT_TIPS{{
    {"自动混合", "按混合比融合游戏原生曝光与独立测光", "推荐默认：游戏曝光异常时自动切测光兜底"},
    {"游戏曝光", "完全采用游戏传给 DLSS 的原生曝光值", "忠于原味，但个别游戏曝光写坏时会忽明忽暗"},
    {"独立测光", "忽略游戏曝光，完全由插件实时测量亮度", "跨场景明暗最平稳一致"},
    {"手动白点", "关闭动态曝光跟随，固定仅按漫反射白点缩放", "适合固定光照或排查曝光波动"},
}};

inline constexpr std::array<OptionTip, 2> NEURAL_TRANSFER_OPT_TIPS{{
    {"有界比值", "温和限制高光区的神经增益比值", "默认稳妥档，防止极端高光过冲爆白"},
    {"一致性", "补偿代理曲线在高光区的压缩（最高放大 4 倍）", "HDR 高光通透感与反差更强烈"},
}};

inline constexpr std::array<OptionTip, 4> MOTION_OPT_TIPS{{
    {"关闭", "不提供运动矢量", "高速运动时防闪烁效果会下降"},
    {"DLSS", "优先读取游戏原生 DLSS 矢量", "无 DLSS 且在最终帧时自动回退已启用的光流着色器"},
    {"Launchpad", "强制使用 ReShade 的 iMMERSE Launchpad 光流", "仅在最终帧且启用该着色器时生效"},
    {"Lumenite", "强制使用 ReShade 的 LumeniteFX 光流", "仅在最终帧且启用该着色器时生效"},
}};

inline constexpr std::array<OptionTip, 3> BEFORE_FG_MOTION_OPT_TIPS{{
    {"待选", "暂停等待您指定替代矢量", ""},
    {"无矢量", "在插帧前以无运动矢量模式运行", ""},
    {"DLSS", "在插帧前改用游戏原生 DLSS 运动矢量", "普通最终帧仍保留您原选的光流"},
}};

inline constexpr std::array<OptionTip, 3> FG_PRESENT_OPT_TIPS{{
    {"关闭", "检测到游戏开启帧生成时，自动暂停呈现阶段叠层", ""},
    {"插帧后", "连同插帧生成的画面逐帧重算", "3x/4x 插帧下耗时成倍暴涨，点选前需弹窗确认"},
    {"插帧前", "在插帧之前只处理真实帧", "强烈推荐：省算力且不破坏插帧流畅度"},
}};

inline constexpr std::array<OptionTip, 3> UI_CORRECTION_OPT_TIPS{{
    {"自动", "默认不改写无 HUD 缓冲，自动隐藏旧缓冲防插帧抖动", ""},
    {"关闭", "直接在带界面的画面上运行，不启用无 HUD 替换", ""},
    {"开启", "在无 HUD 纯净原图上增强后再叠回清晰界面", "若个别游戏标记不准导致 UI 闪烁请切回自动"},
}};

inline constexpr std::array<OptionTip, 3> VULKAN_NR_OPT_TIPS{{
    {"原生", "直接在游戏自身 Vulkan 设备零拷贝运行", "最快且唯一支持超分前后，受限时自动回退"},
    {"D3D12 桥", "通过私有 Direct3D 12 设备桥接运行", "兼容性稳健，仅支持在最终帧运行"},
    {"辅助进程", "交由独立 64 位辅助进程跨进程运行", "隔离度最高，仅支持在最终帧运行"},
}};

inline constexpr std::array<OptionTip, 3> VRAM_CHECK_OPT_TIPS{{
    {"谨慎", "显存逼近安全余量时及时暂停，优先保住游戏帧率", "默认推荐"},
    {"宽松", "允许比谨慎模式多占用约 1 GB 显存", "适合 16 GB 以上大显存显卡"},
    {"关闭", "永不因显存压力主动暂停神经渲染", "显存不足时可能引发卡顿"},
}};

// ResolutionMode special option tips (matching 6 entries of RESOLUTION_MODES; entries 0..3 inherit row tip).
inline constexpr std::array<OptionTip, 6> RESOLUTION_OPT_TIPS{{
    {"完整 100%", "", ""},
    {"质量 67%", "", ""},
    {"均衡 58%", "", ""},
    {"性能 50%", "", ""},
    {"跟随游戏", "直接采用游戏当前 DLSS 内部渲染分辨率", "无 DLSS 运行时自动置灰"},
    {"自定比例", "自由拖动设定 25%–100% 工作分辨率比例", "松开鼠标后一次性重建生效"},
}};

inline constexpr std::array<OptionTip, 3> TOP_ISLAND_POS_OPT_TIPS{{
    {"左上", "停靠于屏幕左上角，避开顶部中央罗盘与状态栏", "钉住帧率胶囊同步生效"},
    {"居中", "默认居中停靠于屏幕顶部", ""},
    {"右上", "停靠于屏幕右上角，适合习惯在右上角查看状态与帧率", "钉住帧率胶囊同步生效"},
}};

inline constexpr std::array<OptionTip, 3> STYLE_C_FRESH_OPT_TIPS{{
    {"自适应", "平时延续记忆减少闪烁，发现暴强就自动转为每帧从零", "默认推荐，压下暴强时可能闪一下，显存占用更高"},
    {"每帧从零", "风格 C 每帧重置网络历史，防止画面暴强与风格漂移", "三档中闪烁最明显，细密纹理处更重"},
    {"延续记忆", "始终保留风格 C 跨帧网络记忆，闪烁最少", "可能复发画面暴强或风格漂移，不会自动压下"},
}};
inline constexpr std::string_view STYLE_C_FRESH_UNAVAILABLE_TIP = "仅在 D3D12 超分前/超分后生效";
inline constexpr std::string_view STYLE_C_ADAPT_WHY_LAYERS = "这档目前等于每帧从零，同一阶段只有一层时生效";
inline constexpr std::string_view STYLE_C_ADAPT_WHY_LATER = "这档目前等于每帧从零，后面的阶段没有叠层时生效";
inline constexpr std::string_view STYLE_C_ADAPT_WHY_STABILIZE = "这档目前等于每帧从零，开启防闪烁后生效";

inline constexpr std::string_view CLARITY_VULKAN_UNSUPPORTED_TIP = "原生 Vulkan 暂不支持";
inline constexpr std::string_view CLARITY_PRE_SR_UNSUPPORTED_TIP = "超分前不支持，介入阶段选超分后或更晚即可使用";

inline constexpr std::array<OptionTip, 3> LATER_LAYER_TIER_OPT_TIPS{{
    {"完整 100%", "后续层与首层同尺寸计算", "默认，画质基准"},
    {"均衡 75%", "后续层两边各按四分之三计算，细节由上一层补足", "每个后续层耗时约省四分之一"},
    {"性能 50%", "后续层两边各减半计算，细节由上一层补足", "首层分辨率较高时，每个后续层耗时约省一半"},
}};
inline constexpr std::string_view LATER_LAYER_TIER_VULKAN_TIP = "原生 Vulkan 暂不支持";
inline constexpr std::string_view LATER_LAYER_TIER_NO_MOTION_TIP = "运动矢量已关闭，复位管线路由页可恢复";
inline constexpr std::string_view LATER_LAYER_TIER_DIFF_STAGE_TIP = "与首层同一介入阶段时生效";

// Choice option label arrays for all remaining CHOICE controls (matching settings_schema.cpp order).
inline constexpr std::array<std::string_view, 3> STYLE_CHOICES{"风格 A", "风格 B", "风格 C"};
inline constexpr std::array<std::string_view, 2> UPSAMPLING_CHOICES{"经典双线性", "边缘感知"};
inline constexpr std::array<std::string_view, 6> ENCODING_CHOICES{
    "自动识别", "线性 BT.709", "标准 sRGB", "HDR10 PQ", "线性 scRGB", "非线性 scRGB"};
inline constexpr std::array<std::string_view, 4> PRIMARIES_CHOICES{"自动识别", "BT.709", "BT.2020", "ACEScg"};
inline constexpr std::array<std::string_view, 2> AUTO_EXPOSURE_MODE_CHOICES{"混合", "切换"};
inline constexpr std::array<std::string_view, 2> EXPOSURE_ADAPT_CHOICES{"即时跟随", "平滑适应"};
inline constexpr std::array<std::string_view, 2> MASK_CHOICES{"自动识别", "关闭"};
inline constexpr std::array<std::string_view, 2> NGX_HOOKS_CHOICES{"自动", "安全关闭"};
inline constexpr std::array<std::string_view, 2> FOREIGN_NR_CHOICES{"自动礼让", "继续运行"};
inline constexpr std::array<std::string_view, 2> STATE_RESTORE_CHOICES{"完整", "最小"};
inline constexpr std::array<std::string_view, 4> LOG_LEVEL_CHOICES{"错误", "警告", "信息", "调试"};

inline constexpr ModalCopy MODAL_FG_PRESENT{
    "插帧后运行性能警告",
    "神经渲染将逐帧处理包含插帧生成画面在内的每一帧输出。在 3x / 4x 帧生成下耗时将成倍暴涨，大幅抵消插帧收益，且生成帧画质不受保证。建议优先选用超分后或插帧前。",
    "保持当前模式",
    "仍然开启",
};

inline constexpr ModalCopy MODAL_CROSS_QUEUE{
    "DX12 跨队列拆分实验警告",
    "允许在不同 GPU 队列之间拆分超分阶段与最终帧叠层。部分游戏可能出现帧率下降或画面同步异常，遇问题请关闭此项。",
    "保持关闭",
    "仍然开启",
};

inline constexpr ModalCopy MODAL_RESTORE_DEFAULTS{
    "恢复全部默认配置",
    "将所有页面的画质、热键与界面设置恢复为出厂默认，总开关状态不变，已保存的自定义预设不会删除。",
    "保持当前设置",
    "确认恢复",
};

namespace preset {
inline constexpr std::string_view CARD_TITLE = "画面预设";                       // A1
inline constexpr std::string_view ROW_KIND = "游戏画风";                         // A2
inline constexpr std::array<std::string_view, 2> KIND_OPTS{"二次元", "写实"};    // A3
inline constexpr std::string_view ROW_LAYERS = "叠加层数";                       // A4
inline constexpr std::array<std::string_view, 2> LAYER_OPTS{"单层", "双层"};     // A5
inline constexpr std::string_view ROW_LEVEL = "风格浓淡";                        // A6
inline constexpr std::array<std::string_view, 3> LEVEL_OPTS{"自然", "均衡", "浓郁"};  // A7
inline constexpr std::string_view ROW_MINE = "我的预设";                         // A8
inline constexpr std::string_view MINE_UNSELECTED = "未选用";                    // A9
inline constexpr std::string_view MINE_EMPTY = "暂无预设";                       // A10
inline constexpr std::string_view DIRTY_MARK = "已调整";                         // A11
inline constexpr std::string_view BTN_REVERT = "还原";                           // A12.0
inline constexpr std::string_view BTN_SAVE = "保存";                             // A12.1
inline constexpr std::string_view ROW_NAME = "预设名称";                         // A13
inline constexpr std::string_view BTN_OK = "确定";                               // A14.0
inline constexpr std::string_view BTN_CANCEL = "取消";                           // A14.1
inline constexpr std::string_view MENU_SAVE_NEW = "将当前效果存为新预设";        // A15
inline constexpr std::string_view FOLD_CUSTOM = "自定义";                        // A16

inline constexpr std::array<OptionTip, 2> KIND_TIPS{{
    {"二次元", "适合卡通渲染、平涂画风的游戏", "光影贴合二次元风格，已适配游戏会保留人物观感"},  // B1
    {"写实", "适合真人比例、写实材质的游戏", "侧重真实光影质感，不开启人物画质"},                // B2
}};
inline constexpr std::array<OptionTip, 2> LAYER_TIPS{{
    {"单层", "画面只处理一遍，帧率更高", "日常游玩优先选这档"},                                  // B3
    {"双层", "叠算两遍，光影层次更深", "掉帧较明显，显卡性能充裕再开"},                          // B4
}};
inline constexpr std::array<OptionTip, 3> LEVEL_TIPS{{
    {"自然", "最贴近游戏原画，只叠加轻度神经渲染光影", ""},                                      // B5
    {"均衡", "兼顾游戏原画与神经渲染质感", "拿不准选哪档时默认用这个"},                          // B6
    {"浓郁", "最偏向神经渲染风格，与原画观感拉得最开", ""},                                      // B7
}};
inline constexpr std::string_view TIP_MINE_L1 = "切换自存预设，或将当前效果另存为新预设";        // B8.1
inline constexpr std::string_view TIP_MINE_L2 = "预设跨游戏共用，每款游戏单独记住各自选用";      // B8.2
inline constexpr std::string_view TIP_REVERT = "放弃当前手动改动，回到所选预设";                 // B9
inline constexpr std::string_view TIP_SAVE_L1 = "将当前画质效果存为自定预设";                    // B10.1
inline constexpr std::string_view TIP_SAVE_L2 = "不存分辨率和曝光，换款游戏也能直接套用";        // B10.2
inline constexpr std::string_view TIP_FOLD = "点击收起卡片，只显示当前预设名";                   // B11
inline constexpr std::string_view TIP_OPEN = "点击展开切换其他预设";                             // B12

inline constexpr std::string_view INPUT_HINT = "输入预设名，支持中英文";                         // C1
inline constexpr std::string_view DEFAULT_NAME_PREFIX = "我的预设";                              // C2
inline constexpr std::string_view ERR_EMPTY = "请先输入预设名";                                  // C3
inline constexpr std::string_view ERR_DUPLICATE = "已有同名预设，请换个名字";                    // C4
inline constexpr std::string_view MODAL_OVERWRITE_TITLE = "覆盖预设";
inline constexpr std::string_view MODAL_OVERWRITE_BODY = "预设“某某”已存在，确定用当前效果覆盖吗？";  // C5
inline constexpr std::string_view MODAL_OVERWRITE_OK = "覆盖";
inline constexpr std::string_view MODAL_DELETE_TITLE = "删除预设";
inline constexpr std::string_view MODAL_DELETE_BODY = "删除“某某”后，所有游戏列表均不再显示，正在使用它的游戏画面不受影响。";  // C6
inline constexpr std::string_view MODAL_DELETE_OK = "删除";
inline constexpr std::string_view MODAL_CANCEL = "取消";
inline constexpr std::string_view ERR_INVALID_CHARS = "名称不能包含 \\/:*?\"<> 和竖线";          // C10
inline constexpr std::string_view ERR_IO_FAILED = "保存失败，请检查磁盘空间后重试";              // C11
inline constexpr std::string_view ERR_TOO_MANY = "最多保存 64 套预设，请先删除旧预设";           // C12
inline constexpr std::string_view ERR_TOO_LONG = "名称最多 24 个字";
inline constexpr std::string_view TIP_ICON_RENAME = "改名";
inline constexpr std::string_view TIP_ICON_DELETE = "删除";
}  // namespace preset

inline constexpr std::string_view ALERT_SAFETY_LOCK_TEXT = "安全保护已暂停帧内阶段并回退至最终帧";
inline constexpr std::string_view ALERT_SAFETY_LOCK_ACTION = "解除锁存（重启生效）";
inline constexpr std::string_view ALERT_MISSING_RUNTIME_TEXT = "未找到运行时：请将 nvngx_dlssnr.dll 放入插件旁 CaLibra 目录后重启";
inline constexpr std::string_view ALERT_COPY_RUNTIME_TEXT = "请将游戏目录中的 nvngx_dlssnr.dll 复制到插件旁 CaLibra 目录后重启";
inline constexpr std::string_view ALERT_BAD_RUNTIME_TEXT = "运行库文件不对或已损坏，请更换正确的 nvngx_dlssnr.dll 后重启";
inline constexpr std::string_view ALERT_DEP_RUNTIME_TEXT = "运行库缺少配套文件，请补齐依赖或更换 nvngx_dlssnr.dll 后重启";
inline constexpr std::string_view ALERT_CONNECTION_LOST_TEXT = "神经渲染连接已中断";
inline constexpr std::string_view ALERT_RETRY_ACTION = "立即重试";
inline constexpr std::string_view ALERT_BEFORE_FG_MOTION_TEXT = "插帧前运动矢量冲突：当前光流在插帧后生成，请指定替代矢量";
inline constexpr std::string_view ALERT_BEFORE_FG_DLSS_ACTION = "改用 DLSS 矢量";
inline constexpr std::string_view ALERT_BEFORE_FG_OFF_ACTION = "设为无矢量";
inline constexpr std::string_view ALERT_DISMISS_ACTION = "收起";

inline constexpr std::array<SettingCopy, 3> CLASSIC_R24_SETTING_COPIES{{
    {"PipelineDiagram", "管线拓扑图", "直观展示渲染链路与第 1 层挂接位置", "点击下方四枚阶段胶囊可直接切换介入点"},
    {"UiPalette", "界面配色", "切换面板流光环、细轨与开关的柔光点缀色", ""},
    {"RestoreAllDefaults", "恢复默认配置", "将全部板块与高级参数一键还原为出厂默认", "点击后需二次确认，当前总开关状态保持不变"},
}};

inline constexpr std::array<SettingCopy, 2> VERTICAL_SETTING_COPY_OVERRIDES{{
    {"PipelineDiagram", "管线路由示意图", "当前渲染管线实时执行拓扑（只读）", "介入阶段与叠加层请在核心画质页统一调整"},
    {"TopIslandPos", "顶岛位置", "设置钉住极简帧率胶囊在屏幕顶部的停靠位置", "若游戏顶部中央有罗盘或血条，可切至左上或右上避让"},
}};

[[nodiscard]] constexpr const SettingCopy* FindVerticalCopy(std::string_view key) noexcept {
  for (const auto& entry : VERTICAL_SETTING_COPY_OVERRIDES) {
    if (entry.key == key) return &entry;
  }
  return FindCopy(key);
}

[[nodiscard]] constexpr const SettingCopy* FindClassicR24Copy(std::string_view key) noexcept {
  for (const auto& entry : CLASSIC_R24_SETTING_COPIES) {
    if (entry.key == key) return &entry;
  }
  return FindCopy(key);
}

inline constexpr ModalCopy CLASSIC_R24_MODAL_RESTORE_DEFAULTS{
    "全部恢复出厂设置",
    "将全部板块与高级参数一键还原为出厂默认（包含快捷键设置），当前总开关状态保持不变。",
    "保持当前设置",
    "确认恢复",
};

inline constexpr std::string_view PASS_DECREASE_TIP = "减少一层神经渲染叠加";
inline constexpr std::string_view PASS_INCREASE_TIP = "新增一层神经渲染叠加（最多 10 层）";

}  // namespace calibra::ui::copy
