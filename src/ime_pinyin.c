/*
 * A7-PenOS Lightweight Mandarin Pinyin IME Engine
 *
 * Pure C11, zero external dependencies, NO <ctype.h> (uClibc-safe).
 * Static tables: 414 syllables (~2801 chars), 742 phrases.
 */
#include "a7os/pinyin.h"

#include <string.h>

typedef struct {
    const char *py;
    const char *chars;
    uint8_t     weight;
} py_syllable_t;

typedef struct {
    const char *py;
    const char *init;
    const char *text;
} py_phrase_t;

/* Strictly sorted in ASCII lexicographical order for binary search. */
static const py_syllable_t k_syllables[] = {
    {"a", "啊阿呵腌嗄", 160u},
    {"ai", "爱矮哀埃挨碍癌艾唉隘", 185u},
    {"an", "安按案暗岸俺鞍氨胺庵", 195u},
    {"ang", "昂肮盎", 60u},
    {"ao", "奥傲熬澳袄凹敖懊翱", 120u},
    {"ba", "把八吧爸巴拔霸罢坝疤芭靶", 215u},
    {"bai", "百白摆败柏拜掰伯", 205u},
    {"ban", "办半班板般版搬伴扮颁瓣斑扳", 205u},
    {"bang", "帮棒绑榜傍镑膀谤", 180u},
    {"bao", "报包保宝抱暴爆薄饱胞剥雹鲍堡", 210u},
    {"bei", "被北备背倍杯悲碑辈贝卑惫焙", 215u},
    {"ben", "本奔笨苯夯", 200u},
    {"beng", "崩蹦泵绷迸蚌", 90u},
    {"bi", "比必笔闭避币壁毕鼻逼彼臂碧弊秘", 215u},
    {"bian", "变边便编遍辩辨扁鞭贬", 205u},
    {"biao", "表标飙彪镖裱", 195u},
    {"bie", "别憋瘪鳖", 175u},
    {"bin", "宾滨彬濒斌摈鬓", 110u},
    {"bing", "并病兵冰饼柄丙秉屏", 195u},
    {"bo", "波播博玻拨脖伯搏泊剥薄勃驳铂菠", 190u},
    {"bu", "不部步布补捕怖簿哺卜", 240u},
    {"ca", "擦嚓礤", 110u},
    {"cai", "才菜采猜财材裁彩踩蔡", 205u},
    {"can", "参残惨餐灿惭蚕", 175u},
    {"cang", "藏仓苍舱沧", 150u},
    {"cao", "草操曹槽糙嘈", 170u},
    {"ce", "测策册侧厕", 185u},
    {"cen", "参岑涔", 50u},
    {"ceng", "层曾蹭", 165u},
    {"cha", "查差插茶察叉刹茬岔碴", 195u},
    {"chai", "拆柴差豺钗", 120u},
    {"chan", "产缠禅阐颤馋蝉铲掺搀", 180u},
    {"chang", "长常场厂唱尝肠畅偿倡敞昌", 220u},
    {"chao", "超朝抄潮吵炒钞嘲巢", 185u},
    {"che", "车撤彻扯澈掣", 200u},
    {"chen", "陈沉晨尘趁臣衬辰称", 180u},
    {"cheng", "成城程称承诚乘呈撑澄惩橙秤", 220u},
    {"chi", "吃持迟池尺齿斥赤翅驰耻痴匙", 200u},
    {"chong", "充重冲虫宠崇涌", 185u},
    {"chou", "抽仇愁臭筹酬稠丑绸", 150u},
    {"chu", "出处初除触储楚础厨畜雏橱锄", 225u},
    {"chua", "欻", 20u},
    {"chuai", "揣踹", 60u},
    {"chuan", "传穿船川串喘椽", 185u},
    {"chuang", "创窗床闯疮", 180u},
    {"chui", "吹垂锤炊捶椎", 130u},
    {"chun", "春纯唇醇蠢淳", 160u},
    {"chuo", "戳绰辍", 70u},
    {"ci", "词次此磁辞刺瓷慈赐茨雌", 210u},
    {"cong", "从聪葱丛匆囱", 205u},
    {"cou", "凑", 80u},
    {"cu", "粗促醋簇卒", 140u},
    {"cuan", "窜攒篡", 65u},
    {"cui", "催脆翠摧粹崔", 130u},
    {"cun", "存村寸", 185u},
    {"cuo", "错措搓挫撮", 195u},
    {"da", "大打答达搭嗒瘩", 240u},
    {"dai", "代带待袋戴呆贷逮怠歹殆", 210u},
    {"dan", "但单担蛋淡胆弹诞丹氮耽", 215u},
    {"dang", "当党档挡荡铛", 215u},
    {"dao", "到道导倒刀岛盗稻悼捣祷", 230u},
    {"de", "的得德底地", 255u},
    {"dei", "得", 90u},
    {"den", "扽", 20u},
    {"deng", "等灯登邓凳瞪澄", 205u},
    {"di", "地的第低底敌递帝弟滴抵笛蒂堤", 235u},
    {"dia", "嗲", 20u},
    {"dian", "点电典店垫颠淀殿碘", 225u},
    {"diao", "调掉吊雕钓刁", 175u},
    {"die", "跌叠蝶爹碟谍", 140u},
    {"ding", "定顶订丁盯钉鼎叮锭", 210u},
    {"diu", "丢", 135u},
    {"dong", "动东冬懂洞冻董栋", 215u},
    {"dou", "都斗豆抖逗陡兜窦", 210u},
    {"du", "度读独都毒督渡堵肚杜赌镀", 220u},
    {"duan", "段断短端锻", 195u},
    {"dui", "对队堆兑", 225u},
    {"dun", "顿盾蹲吨敦钝炖", 150u},
    {"duo", "多朵夺躲舵惰堕哆跺", 225u},
    {"e", "饿额恶鹅俄哦阿扼遏鄂愕", 175u},
    {"ei", "诶", 40u},
    {"en", "嗯恩摁", 145u},
    {"eng", "鞥", 15u},
    {"er", "而二儿耳尔饵贰", 220u},
    {"fa", "发法罚乏伐阀砝", 230u},
    {"fan", "反翻饭范繁凡犯返泛番烦帆贩", 210u},
    {"fang", "方放房防访仿芳妨纺", 225u},
    {"fei", "非费飞废肥肺匪啡沸菲", 205u},
    {"fen", "分份粉纷奋愤氛芬粪焚", 220u},
    {"feng", "风封丰峰蜂缝疯逢奉凤锋", 205u},
    {"fiao", "覅", 10u},
    {"fo", "佛", 110u},
    {"fou", "否缶", 150u},
    {"fu", "复服副富附符付负父夫扶福府幅腐浮伏肤妇抚", 220u},
    {"ga", "尬嘎咖噶", 80u},
    {"gai", "该改概盖钙丐", 210u},
    {"gan", "干感敢赶甘肝杆秆赣尴", 215u},
    {"gang", "刚港钢纲岗缸杠", 195u},
    {"gao", "高告搞稿糕膏皋", 225u},
    {"ge", "个各格歌哥割革隔阁葛鸽胳", 240u},
    {"gei", "给", 220u},
    {"gen", "跟根亘", 205u},
    {"geng", "更耕梗颈耿羹", 200u},
    {"gong", "工公共功攻供宫弓贡巩汞", 225u},
    {"gou", "够购构狗勾沟钩苟垢", 195u},
    {"gu", "古故固股估顾骨鼓谷孤姑雇菇辜", 205u},
    {"gua", "挂瓜刮寡卦褂", 160u},
    {"guai", "怪乖拐", 150u},
    {"guan", "关管观官馆惯贯冠罐灌", 220u},
    {"guang", "光广逛", 200u},
    {"gui", "规贵归鬼柜轨桂跪硅龟", 200u},
    {"gun", "滚棍辊", 120u},
    {"guo", "国过果锅郭裹", 235u},
    {"ha", "哈蛤", 150u},
    {"hai", "还海害孩咳氦骇骸", 220u},
    {"han", "汉含寒喊汗韩涵旱罕焊憾", 200u},
    {"hang", "行航杭夯巷", 185u},
    {"hao", "好号毫耗浩豪嚎郝", 235u},
    {"he", "和合何河核喝盒贺荷赫吓鹤禾", 240u},
    {"hei", "黑嘿", 185u},
    {"hen", "很恨狠痕", 220u},
    {"heng", "横恒衡哼亨", 160u},
    {"hong", "红宏洪轰哄烘虹鸿", 195u},
    {"hou", "后候厚猴喉侯吼", 225u},
    {"hu", "户护互呼湖胡乎忽虎狐糊壶弧", 210u},
    {"hua", "化话画花划华滑哗桦", 225u},
    {"huai", "坏怀划淮槐", 185u},
    {"huan", "换还环欢缓患幻唤焕痪", 210u},
    {"huang", "黄皇荒慌晃谎煌惶簧", 185u},
    {"hui", "会回汇灰挥恢辉毁绘慧惠悔徽", 230u},
    {"hun", "混婚魂昏浑荤", 170u},
    {"huo", "活或火获货伙豁霍惑祸", 215u},
    {"ji", "机及己记计基几集技级极激既济季际寄绩击积迹疾饥鸡", 240u},
    {"jia", "家加价假架驾夹佳甲嫁嘉钾", 235u},
    {"jian", "件建间见简坚检减剪兼肩尖监键健践渐剑鉴荐", 235u},
    {"jiang", "将讲江降奖强姜疆酱浆匠", 215u},
    {"jiao", "教交较角叫脚觉校焦胶骄浇搅轿", 225u},
    {"jie", "解接结界节阶姐借介街截洁杰届戒捷竭", 230u},
    {"jin", "进今金近仅紧尽禁斤筋浸津锦", 230u},
    {"jing", "经精京境静景警镜竟净径敬竞晶睛茎", 230u},
    {"jiong", "窘炯迥", 60u},
    {"jiu", "就九久旧救究酒纠舅疚", 235u},
    {"ju", "局据具举句居聚距拒剧巨俱橘菊拘", 220u},
    {"juan", "卷捐圈倦绢眷", 170u},
    {"jue", "觉决绝掘爵倔厥", 205u},
    {"jun", "军均君俊菌骏峻", 185u},
    {"ka", "卡咖喀咔", 175u},
    {"kai", "开凯慨楷揩", 230u},
    {"kan", "看刊砍堪勘坎侃", 220u},
    {"kang", "抗康慷扛亢炕", 175u},
    {"kao", "考靠烤拷", 205u},
    {"ke", "可科课克客刻颗壳渴咳棵苛", 235u},
    {"kei", "克", 20u},
    {"ken", "肯啃恳垦", 160u},
    {"keng", "坑吭", 120u},
    {"kong", "空控恐孔", 215u},
    {"kou", "口扣寇抠", 205u},
    {"ku", "苦库哭酷裤枯窟", 185u},
    {"kua", "跨夸垮挎胯", 150u},
    {"kuai", "快块会筷", 215u},
    {"kuan", "宽款髋", 180u},
    {"kuang", "况矿框狂旷眶", 185u},
    {"kui", "亏愧溃馈奎窥葵盔", 130u},
    {"kun", "困昆捆坤", 175u},
    {"kuo", "扩括阔廓", 175u},
    {"la", "拉啦辣腊蜡喇垃", 195u},
    {"lai", "来赖莱", 235u},
    {"lan", "蓝栏览烂兰懒篮拦缆婪", 195u},
    {"lang", "浪朗狼廊郎琅", 165u},
    {"lao", "老劳牢捞涝姥烙酪", 215u},
    {"le", "了乐勒肋", 245u},
    {"lei", "类累雷泪垒勒蕾肋", 205u},
    {"leng", "冷愣棱", 175u},
    {"li", "里理力利立历离例礼李丽励粒厉梨璃黎", 240u},
    {"lia", "俩", 120u},
    {"lian", "连联练脸链恋廉莲怜炼", 215u},
    {"liang", "两量亮良粮凉辆梁谅晾", 220u},
    {"liao", "了料聊疗辽僚寥撩", 195u},
    {"lie", "列烈裂猎劣冽", 195u},
    {"lin", "林临邻淋磷琳凛吝", 185u},
    {"ling", "领令另零灵龄铃凌陵玲岭", 215u},
    {"liu", "流六留刘柳硫溜榴", 215u},
    {"lo", "咯", 30u},
    {"long", "龙隆笼拢聋垄", 185u},
    {"lou", "楼漏露陋搂娄", 175u},
    {"lu", "路录陆露律鲁炉鹿芦颅卤", 215u},
    {"luan", "乱卵峦", 165u},
    {"lue", "略掠", 150u},
    {"lun", "论轮伦仑沦", 200u},
    {"luo", "落罗络逻螺裸洛骆", 200u},
    {"lv", "率绿旅律虑滤铝履屡氯驴", 205u},
    {"lve", "略掠", 150u},
    {"ma", "吗妈马码麻骂抹玛", 225u},
    {"mai", "买卖麦脉迈埋", 205u},
    {"man", "满慢漫曼瞒蛮蔓", 205u},
    {"mang", "忙盲茫芒莽", 175u},
    {"mao", "毛冒猫贸帽矛茂貌锚", 195u},
    {"me", "么嘛", 215u},
    {"mei", "没每美媒妹眉梅煤枚魅霉镁", 235u},
    {"men", "们门闷", 230u},
    {"meng", "梦猛蒙盟萌孟朦锰", 185u},
    {"mi", "密米秘迷蜜谜弥觅眯", 205u},
    {"mian", "面免棉眠绵勉缅", 220u},
    {"miao", "秒妙描苗庙瞄渺", 185u},
    {"mie", "灭蔑", 145u},
    {"min", "民敏悯闽皿", 215u},
    {"ming", "明名命鸣铭冥", 225u},
    {"miu", "谬", 60u},
    {"mo", "模末磨默膜魔莫摸墨摩脉抹", 210u},
    {"mou", "某谋眸", 175u},
    {"mu", "目母木幕墓牧慕募亩穆拇", 215u},
    {"na", "那拿哪纳呐钠娜", 230u},
    {"nai", "乃奶耐奈氖", 175u},
    {"nan", "难南男楠", 215u},
    {"nang", "囊", 90u},
    {"nao", "脑闹恼挠", 185u},
    {"ne", "呢哪", 195u},
    {"nei", "内哪", 215u},
    {"nen", "嫩", 110u},
    {"neng", "能", 235u},
    {"ni", "你尼泥拟逆匿腻妮霓", 245u},
    {"nian", "年念粘碾酿捻", 235u},
    {"niang", "娘酿", 140u},
    {"niao", "鸟尿", 150u},
    {"nie", "捏聂镍孽", 110u},
    {"nin", "您", 205u},
    {"ning", "宁凝拧柠咛", 160u},
    {"niu", "牛纽扭钮", 180u},
    {"nong", "农浓弄", 195u},
    {"nou", "耨", 20u},
    {"nu", "努怒奴", 180u},
    {"nuan", "暖", 175u},
    {"nue", "虐疟", 90u},
    {"nuo", "诺挪懦糯", 145u},
    {"nv", "女", 215u},
    {"nve", "虐疟", 90u},
    {"o", "哦噢喔", 140u},
    {"ou", "欧偶呕鸥藕", 155u},
    {"pa", "怕爬趴帕扒琶", 185u},
    {"pai", "拍排派牌徘湃", 205u},
    {"pan", "判盘盼攀叛潘畔", 190u},
    {"pang", "旁胖庞磅膀", 175u},
    {"pao", "跑泡炮抛袍刨", 190u},
    {"pei", "配培陪赔佩沛胚", 195u},
    {"pen", "喷盆", 145u},
    {"peng", "朋碰捧棚膨彭烹蓬", 195u},
    {"pi", "批皮疲脾匹辟披屁僻啤譬", 195u},
    {"pian", "片篇偏骗便翩", 205u},
    {"piao", "票飘漂朴瓢", 190u},
    {"pie", "撇瞥", 100u},
    {"pin", "品拼频贫聘", 205u},
    {"ping", "平屏评瓶凭乒萍坪", 220u},
    {"po", "破迫坡颇婆泼魄泊", 195u},
    {"pou", "剖", 100u},
    {"pu", "普谱铺扑朴葡瀑浦蒲", 195u},
    {"qi", "起其期气七企器奇齐启弃妻汽欺旗棋骑漆泣祈", 235u},
    {"qia", "恰卡掐洽", 130u},
    {"qian", "前千签钱欠浅迁牵谦铅潜遣歉", 230u},
    {"qiang", "强抢墙枪腔", 205u},
    {"qiao", "桥巧敲悄瞧乔侨壳翘撬", 180u},
    {"qie", "且切窃茄怯", 205u},
    {"qin", "亲勤侵琴禽秦寝沁", 195u},
    {"qing", "请情清轻青庆晴倾氢卿", 230u},
    {"qiong", "穷琼穹", 130u},
    {"qiu", "求球秋丘囚酋", 210u},
    {"qu", "去区取曲趣趋驱渠屈娶躯", 230u},
    {"quan", "全权圈泉劝拳犬券", 220u},
    {"que", "确缺却雀瘸", 210u},
    {"qun", "群裙", 190u},
    {"ran", "然燃染冉", 210u},
    {"rang", "让嚷壤攘", 215u},
    {"rao", "绕扰饶", 150u},
    {"re", "热惹", 205u},
    {"ren", "人任认忍仁刃韧", 245u},
    {"reng", "仍扔", 190u},
    {"ri", "日", 225u},
    {"rong", "容融荣绒熔溶", 205u},
    {"rou", "肉柔揉", 180u},
    {"ru", "如入乳辱儒茹", 225u},
    {"rua", "挼", 15u},
    {"ruan", "软阮", 185u},
    {"rui", "瑞锐蕊", 145u},
    {"run", "润闰", 145u},
    {"ruo", "若弱", 185u},
    {"sa", "撒洒萨", 150u},
    {"sai", "赛塞腮", 180u},
    {"san", "三散伞", 220u},
    {"sang", "丧桑嗓", 125u},
    {"sao", "扫骚嫂噪", 175u},
    {"se", "色涩瑟塞", 205u},
    {"sen", "森", 145u},
    {"seng", "僧", 90u},
    {"sha", "杀沙傻啥纱刹煞", 185u},
    {"shai", "晒筛", 140u},
    {"shan", "山善删闪单衫扇陕擅", 210u},
    {"shang", "上商伤赏尚晌", 240u},
    {"shao", "少烧稍绍哨梢勺", 215u},
    {"she", "设社涉射舍舌蛇摄奢", 220u},
    {"shei", "谁", 185u},
    {"shen", "什深身神审申伸甚肾慎渗", 235u},
    {"sheng", "生声省升胜剩圣盛绳", 235u},
    {"shi", "是时十事使师市实始世识示式试室视石食势适史诗", 250u},
    {"shou", "手收受首守售瘦寿兽授", 230u},
    {"shu", "数书树属术输熟述束舒署叔鼠蔬疏", 235u},
    {"shua", "刷耍", 170u},
    {"shuai", "率衰摔帅甩", 160u},
    {"shuan", "栓拴", 90u},
    {"shuang", "双爽霜", 190u},
    {"shui", "水谁税睡", 225u},
    {"shun", "顺瞬", 185u},
    {"shuo", "说硕烁", 235u},
    {"si", "四思司死私丝似斯寺饲撕", 225u},
    {"song", "送松宋诵耸讼", 195u},
    {"sou", "搜艘嗽", 175u},
    {"su", "速素诉苏宿塑俗肃酥", 210u},
    {"suan", "算酸蒜", 210u},
    {"sui", "虽随岁碎遂髓穗", 210u},
    {"sun", "损孙笋", 170u},
    {"suo", "所缩锁索唆", 220u},
    {"ta", "他她它塔踏塌", 240u},
    {"tai", "太台态抬泰胎苔", 220u},
    {"tan", "谈探炭坦摊叹坛滩弹贪毯碳", 205u},
    {"tang", "堂糖躺汤唐塘烫膛", 190u},
    {"tao", "套讨逃陶淘桃涛掏", 195u},
    {"te", "特", 215u},
    {"tei", "忒", 20u},
    {"teng", "疼腾藤滕", 170u},
    {"ti", "体提题替梯踢剔涕屉", 230u},
    {"tian", "天田填添甜", 230u},
    {"tiao", "条调跳挑", 215u},
    {"tie", "贴铁帖", 185u},
    {"ting", "听停庭厅挺亭艇", 220u},
    {"tong", "同通统痛童铜筒桐", 235u},
    {"tou", "头投透偷", 220u},
    {"tu", "图土突途涂吐徒兔凸屠", 220u},
    {"tuan", "团湍", 195u},
    {"tui", "推退腿颓", 205u},
    {"tun", "吞屯囤臀", 120u},
    {"tuo", "托脱拖妥拓驼椭", 195u},
    {"wa", "挖瓦娃哇蛙袜", 175u},
    {"wai", "外歪", 220u},
    {"wan", "完万晚玩碗弯湾顽挽丸", 230u},
    {"wang", "网望王往忘旺亡汪", 230u},
    {"wei", "为位未微维伟围委危唯尾味卫威喂违伪胃", 245u},
    {"wen", "文问温闻稳吻纹蚊", 235u},
    {"weng", "翁嗡", 90u},
    {"wo", "我握卧窝沃蜗", 245u},
    {"wu", "无五物务武午误屋舞污悟雾吴伍乌", 235u},
    {"xi", "系西习细希吸洗喜息席稀悉惜夕袭戏溪锡", 235u},
    {"xia", "下夏吓狭峡霞瞎虾厦", 235u},
    {"xian", "现先线限县显险献鲜闲贤弦衔腺仙掀", 235u},
    {"xiang", "想向像项相响详享香箱乡象橡", 235u},
    {"xiao", "小校消笑效销晓肖削孝宵萧", 235u},
    {"xie", "些写谢协鞋血斜泄携卸屑谐邪", 230u},
    {"xin", "新心信辛薪欣锌芯", 235u},
    {"xing", "行性形星兴醒姓幸刑杏腥", 235u},
    {"xiong", "兄胸雄熊凶", 180u},
    {"xiu", "修休秀袖嗅锈羞", 205u},
    {"xu", "需须许续序虚徐蓄叙绪旭", 220u},
    {"xuan", "选宣旋悬轩玄", 210u},
    {"xue", "学雪血削穴靴", 230u},
    {"xun", "讯训寻循迅旬询勋巡", 200u},
    {"ya", "压亚牙雅押呀鸭芽崖哑讶", 205u},
    {"yan", "研验言眼严演沿烟盐颜延厌炎岩宴掩燕", 225u},
    {"yang", "样养阳洋央扬氧羊痒仰", 230u},
    {"yao", "要药摇邀遥腰咬耀窑妖", 235u},
    {"ye", "也业夜页野爷叶液耶咽", 235u},
    {"yi", "一以已意易义议移医依亿艺益异仪遗衣疑椅译亦", 250u},
    {"yin", "因音引印银阴隐饮殷姻吟", 230u},
    {"ying", "应影英营硬迎映赢鹰婴", 230u},
    {"yo", "哟", 60u},
    {"yong", "用永拥勇泳涌佣庸", 230u},
    {"you", "有又由游友优右油邮尤幼犹诱悠幽", 245u},
    {"yu", "于与语预遇余育域鱼雨宇玉欲愈御羽浴誉喻", 235u},
    {"yuan", "元原员院远园源愿圆缘援冤", 230u},
    {"yue", "月约越阅乐跃岳粤", 225u},
    {"yun", "云运允匀孕晕韵", 215u},
    {"za", "杂砸咱扎", 150u},
    {"zai", "在再载灾栽宰", 245u},
    {"zan", "暂赞咱攒", 185u},
    {"zang", "脏葬藏", 150u},
    {"zao", "早造遭噪燥灶枣糟", 215u},
    {"ze", "则责择泽", 210u},
    {"zei", "贼", 110u},
    {"zen", "怎", 215u},
    {"zeng", "增曾赠", 200u},
    {"zha", "查扎炸眨闸渣榨", 160u},
    {"zhai", "摘窄债宅斋", 155u},
    {"zhan", "站战展占粘暂斩湛", 210u},
    {"zhang", "张长章账涨掌丈障彰", 220u},
    {"zhao", "找照着招召赵兆罩", 215u},
    {"zhe", "这着者折哲遮浙", 248u},
    {"zhei", "这", 70u},
    {"zhen", "真针阵镇振珍诊震贞", 225u},
    {"zheng", "正整政证争征症挣郑", 230u},
    {"zhi", "知只之直制指纸值治志质至支置职执止智植致", 245u},
    {"zhong", "中种重终钟忠众肿", 250u},
    {"zhou", "周洲州舟轴昼皱粥", 205u},
    {"zhu", "主住注助著驻猪柱祝逐煮筑朱珠", 235u},
    {"zhua", "抓爪", 145u},
    {"zhuai", "拽", 60u},
    {"zhuan", "转专传赚砖撰", 210u},
    {"zhuang", "装状撞壮庄妆桩", 205u},
    {"zhui", "追坠缀锥", 165u},
    {"zhun", "准", 205u},
    {"zhuo", "桌捉着卓琢酌拙", 185u},
    {"zi", "自字子资紫仔姿滋籽", 235u},
    {"zong", "总宗综纵踪棕", 215u},
    {"zou", "走奏邹", 210u},
    {"zu", "组族足阻祖租卒", 215u},
    {"zuan", "钻纂", 145u},
    {"zui", "最嘴罪醉", 225u},
    {"zun", "尊遵", 160u},
    {"zuo", "作做坐左座昨佐", 235u},
};

static const py_phrase_t k_phrases[] = {
    {"nihao", "nh", "你好"},
    {"xiexie", "xx", "谢谢"},
    {"zaijian", "zj", "再见"},
    {"duibuqi", "dbq", "对不起"},
    {"meiguanxi", "mgx", "没关系"},
    {"keyi", "ky", "可以"},
    {"bushi", "bs", "不是"},
    {"shenme", "sm", "什么"},
    {"weishenme", "wsm", "为什么"},
    {"zenme", "zm", "怎么"},
    {"zenmeyang", "zmy", "怎么样"},
    {"nali", "nl", "哪里"},
    {"shihou", "sh", "时候"},
    {"jintian", "jt", "今天"},
    {"mingtian", "mt", "明天"},
    {"zuotian", "zt", "昨天"},
    {"xianzai", "xz", "现在"},
    {"yijing", "yj", "已经"},
    {"feichang", "fc", "非常"},
    {"juede", "jd", "觉得"},
    {"xuyao", "xy", "需要"},
    {"zhidao", "zd", "知道"},
    {"xihuan", "xh", "喜欢"},
    {"wenti", "wt", "问题"},
    {"fangfa", "ff", "方法"},
    {"shijian", "sj", "时间"},
    {"difang", "df", "地方"},
    {"pengyou", "py", "朋友"},
    {"laoshi", "ls", "老师"},
    {"tongxue", "tx", "同学"},
    {"xuesheng", "xs", "学生"},
    {"gongzuo", "gz", "工作"},
    {"shenghuo", "sh", "生活"},
    {"women", "wm", "我们"},
    {"nimen", "nm", "你们"},
    {"tamen", "tm", "他们"},
    {"dajia", "dj", "大家"},
    {"ziji", "zj", "自己"},
    {"yinwei", "yw", "因为"},
    {"suoyi", "sy", "所以"},
    {"danshi", "ds", "但是"},
    {"ruguo", "rg", "如果"},
    {"suiran", "sr", "虽然"},
    {"erqie", "eq", "而且"},
    {"huozhe", "hz", "或者"},
    {"meiyou", "my", "没有"},
    {"haiyou", "hy", "还有"},
    {"yiyang", "yy", "一样"},
    {"yiqi", "yq", "一起"},
    {"yizhi", "yz", "一直"},
    {"yiban", "yb", "一般"},
    {"yiding", "yd", "一定"},
    {"yinggai", "yg", "应该"},
    {"keneng", "kn", "可能"},
    {"bixu", "bx", "必须"},
    {"buneng", "bn", "不能"},
    {"buhui", "bh", "不会"},
    {"buyong", "by", "不用"},
    {"buyao", "by", "不要"},
    {"bucuo", "bc", "不错"},
    {"henhao", "hh", "很好"},
    {"taihao", "th", "太好"},
    {"zhende", "zd", "真的"},
    {"queshi", "qs", "确实"},
    {"dangran", "dr", "当然"},
    {"xiwang", "xw", "希望"},
    {"ganjue", "gj", "感觉"},
    {"renwei", "rw", "认为"},
    {"mingbai", "mb", "明白"},
    {"lijie", "lj", "理解"},
    {"kaishi", "ks", "开始"},
    {"jieshu", "js", "结束"},
    {"wancheng", "wc", "完成"},
    {"jixu", "jx", "继续"},
    {"zhunbei", "zb", "准备"},
    {"jihua", "jh", "计划"},
    {"mubiao", "mb", "目标"},
    {"nuli", "nl", "努力"},
    {"jianchi", "jc", "坚持"},
    {"tigao", "tg", "提高"},
    {"jinbu", "jb", "进步"},
    {"jiayou", "jy", "加油"},
    {"chenggong", "cg", "成功"},
    {"shibai", "sb", "失败"},
    {"bangzhu", "bz", "帮助"},
    {"ganxie", "gx", "感谢"},
    {"huanying", "hy", "欢迎"},
    {"qingwen", "qw", "请问"},
    {"buhaoyisi", "bhys", "不好意思"},
    {"mafan", "mf", "麻烦"},
    {"zaoshanghao", "zsh", "早上好"},
    {"wanshanghao", "wsh", "晚上好"},
    {"wanan", "wa", "晚安"},
    {"zhoumo", "zm", "周末"},
    {"xingqi", "xq", "星期"},
    {"shangwu", "sw", "上午"},
    {"xiawu", "xw", "下午"},
    {"wanshang", "ws", "晚上"},
    {"gangcai", "gc", "刚才"},
    {"mashang", "ms", "马上"},
    {"yihou", "yh", "以后"},
    {"yiqian", "yq", "以前"},
    {"zhihou", "zh", "之后"},
    {"zhiqian", "zq", "之前"},
    {"zuihou", "zh", "最后"},
    {"zhenghao", "zh", "正好"},
    {"zuijin", "zj", "最近"},
    {"jingchang", "jc", "经常"},
    {"zongshi", "zs", "总是"},
    {"youshi", "ys", "有时"},
    {"zhongyu", "zy", "终于"},
    {"qishi", "qs", "其实"},
    {"yuanlai", "yl", "原来"},
    {"dagai", "dg", "大概"},
    {"zuoyou", "zy", "左右"},
    {"duoshao", "ds", "多少"},
    {"jige", "jg", "几个"},
    {"quanbu", "qb", "全部"},
    {"suoyou", "sy", "所有"},
    {"qita", "qt", "其他"},
    {"lingwai", "lw", "另外"},
    {"tebie", "tb", "特别"},
    {"zhongyao", "zy", "重要"},
    {"jiandan", "jd", "简单"},
    {"rongyi", "ry", "容易"},
    {"kunnan", "kn", "困难"},
    {"fuza", "fz", "复杂"},
    {"qingchu", "qc", "清楚"},
    {"zixi", "zx", "仔细"},
    {"renzhen", "rz", "认真"},
    {"kaixin", "kx", "开心"},
    {"gaoxing", "gx", "高兴"},
    {"kuaile", "kl", "快乐"},
    {"manyi", "my", "满意"},
    {"fangbian", "fb", "方便"},
    {"anquan", "aq", "安全"},
    {"jiankang", "jk", "健康"},
    {"zhuyi", "zy", "注意"},
    {"xiaoxin", "xx", "小心"},
    {"xiuxi", "xx", "休息"},
    {"yundong", "yd", "运动"},
    {"chifan", "cf", "吃饭"},
    {"heshui", "hs", "喝水"},
    {"shuijiao", "sj", "睡觉"},
    {"qichuang", "qc", "起床"},
    {"huijia", "hj", "回家"},
    {"tianqi", "tq", "天气"},
    {"xiayu", "xy", "下雨"},
    {"qingtian", "qt", "晴天"},
    {"jiaren", "jr", "家人"},
    {"baba", "bb", "爸爸"},
    {"mama", "mm", "妈妈"},
    {"haizi", "hz", "孩子"},
    {"shiqing", "sq", "事情"},
    {"qingkuang", "qk", "情况"},
    {"yuanyin", "yy", "原因"},
    {"jieguo", "jg", "结果"},
    {"guocheng", "gc", "过程"},
    {"xiaoguo", "xg", "效果"},
    {"yingxiang", "yx", "影响"},
    {"jianyi", "jy", "建议"},
    {"yijian", "yj", "意见"},
    {"jueding", "jd", "决定"},
    {"xuanze", "xz", "选择"},
    {"jihui", "jh", "机会"},
    {"tiaojian", "tj", "条件"},
    {"yaoqiu", "yq", "要求"},
    {"biaozhun", "bz", "标准"},
    {"jingyan", "jy", "经验"},
    {"nengli", "nl", "能力"},
    {"shuiping", "sp", "水平"},
    {"xiguan", "xg", "习惯"},
    {"xingqu", "xq", "兴趣"},
    {"taidu", "td", "态度"},
    {"fangan", "fa", "方案"},
    {"bijiao", "bj", "比较"},
    {"bianhua", "bh", "变化"},
    {"fazhan", "fz", "发展"},
    {"zengjia", "zj", "增加"},
    {"jianshao", "js", "减少"},
    {"faxian", "fx", "发现"},
    {"jiancha", "jc", "检查"},
    {"jiejue", "jj", "解决"},
    {"chuli", "cl", "处理"},
    {"shiyong", "sy", "使用"},
    {"liyong", "ly", "利用"},
    {"zhichi", "zc", "支持"},
    {"tigong", "tg", "提供"},
    {"baokuo", "bk", "包括"},
    {"shuyu", "sy", "属于"},
    {"guanyu", "gy", "关于"},
    {"tongguo", "tg", "通过"},
    {"anzhao", "az", "按照"},
    {"genju", "gj", "根据"},
    {"diyi", "dy", "第一"},
    {"dier", "de", "第二"},
    {"disan", "ds", "第三"},
    {"xuexi", "xx", "学习"},
    {"fuxi", "fx", "复习"},
    {"yuxi", "yx", "预习"},
    {"cuoti", "ct", "错题"},
    {"cuotiben", "ctb", "错题本"},
    {"cuotiji", "ctj", "错题集"},
    {"biji", "bj", "笔记"},
    {"bijiben", "bjb", "笔记本"},
    {"danci", "dc", "单词"},
    {"shengci", "sc", "生词"},
    {"shengciben", "scb", "生词本"},
    {"cidian", "cd", "词典"},
    {"cidianbi", "cdb", "词典笔"},
    {"youdao", "yd", "有道"},
    {"youdaocidian", "ydcd", "有道词典"},
    {"fanyi", "fy", "翻译"},
    {"saoci", "sc", "扫词"},
    {"saomiao", "sm", "扫描"},
    {"chaci", "cc", "查词"},
    {"yingyu", "yy", "英语"},
    {"yuwen", "yw", "语文"},
    {"shuxue", "sx", "数学"},
    {"wuli", "wl", "物理"},
    {"huaxue", "hx", "化学"},
    {"lishi", "ls", "历史"},
    {"dili", "dl", "地理"},
    {"shengwu", "sw", "生物"},
    {"zhengzhi", "zz", "政治"},
    {"timu", "tm", "题目"},
    {"daan", "da", "答案"},
    {"jiexi", "jx", "解析"},
    {"jieda", "jd", "解答"},
    {"zongjie", "zj", "总结"},
    {"zhongdian", "zd", "重点"},
    {"nandian", "nd", "难点"},
    {"kaodian", "kd", "考点"},
    {"zhishidian", "zsd", "知识点"},
    {"gongshi", "gs", "公式"},
    {"dingli", "dl", "定理"},
    {"fangcheng", "fc", "方程"},
    {"fangchengzu", "fcz", "方程组"},
    {"budengshi", "bds", "不等式"},
    {"hanshu", "hs", "函数"},
    {"jihe", "jh", "几何"},
    {"daishu", "ds", "代数"},
    {"gailv", "gl", "概率"},
    {"tongji", "tj", "统计"},
    {"xiangliang", "xl", "向量"},
    {"juzhen", "jz", "矩阵"},
    {"weijifen", "wjf", "微积分"},
    {"zuobiaoxi", "zbx", "坐标系"},
    {"pingjunzhi", "pjz", "平均值"},
    {"zuidazhi", "zdz", "最大值"},
    {"zuixiaozhi", "zxz", "最小值"},
    {"yuedu", "yd", "阅读"},
    {"yuedulijie", "ydlj", "阅读理解"},
    {"zuowen", "zw", "作文"},
    {"tingli", "tl", "听力"},
    {"kouyu", "ky", "口语"},
    {"beisong", "bs", "背诵"},
    {"jiyi", "jy", "记忆"},
    {"kaoshi", "ks", "考试"},
    {"chengji", "cj", "成绩"},
    {"zuoye", "zy", "作业"},
    {"ketang", "kt", "课堂"},
    {"jiangyi", "jy", "讲义"},
    {"kecheng", "kc", "课程"},
    {"keben", "kb", "课本"},
    {"jiaocai", "jc", "教材"},
    {"lianxi", "lx", "练习"},
    {"lianxice", "lxc", "练习册"},
    {"xiti", "xt", "习题"},
    {"zhenti", "zt", "真题"},
    {"shijuan", "sj", "试卷"},
    {"qizhong", "qz", "期中"},
    {"qimo", "qm", "期末"},
    {"moni", "mn", "模拟"},
    {"gaokao", "gk", "高考"},
    {"zhongkao", "zk", "中考"},
    {"kaoyan", "ky", "考研"},
    {"siji", "sj", "四级"},
    {"liuji", "lj", "六级"},
    {"yasi", "ys", "雅思"},
    {"tuofu", "tf", "托福"},
    {"fenshu", "fs", "分数"},
    {"manfen", "mf", "满分"},
    {"jige", "jg", "及格"},
    {"paiming", "pm", "排名"},
    {"nianji", "nj", "年级"},
    {"banji", "bj", "班级"},
    {"xueke", "xk", "学科"},
    {"cihui", "ch", "词汇"},
    {"duanyu", "dy", "短语"},
    {"liju", "lj", "例句"},
    {"yufa", "yf", "语法"},
    {"yinbiao", "yb", "音标"},
    {"fayin", "fy", "发音"},
    {"pinxie", "px", "拼写"},
    {"moxie", "mx", "默写"},
    {"tingxie", "tx", "听写"},
    {"langdu", "ld", "朗读"},
    {"zaoju", "zj", "造句"},
    {"xuanzeti", "xzt", "选择题"},
    {"tiankongti", "tkt", "填空题"},
    {"jisuanti", "jst", "计算题"},
    {"yingyongti", "yyt", "应用题"},
    {"zhengmingti", "zmt", "证明题"},
    {"wendati", "wdt", "问答题"},
    {"silu", "sl", "思路"},
    {"buzhou", "bz", "步骤"},
    {"fenxi", "fx", "分析"},
    {"tuidao", "td", "推导"},
    {"zhengming", "zm", "证明"},
    {"jisuan", "js", "计算"},
    {"yunsuan", "ys", "运算"},
    {"cankao", "ck", "参考"},
    {"shiyan", "sy", "实验"},
    {"baogao", "bg", "报告"},
    {"lunwen", "lw", "论文"},
    {"ziliao", "zl", "资料"},
    {"wenxian", "wx", "文献"},
    {"wenzhang", "wz", "文章"},
    {"duanluo", "dl", "段落"},
    {"juzi", "jz", "句子"},
    {"ciyu", "cy", "词语"},
    {"hanzi", "hz", "汉字"},
    {"chengyu", "cy", "成语"},
    {"gushi", "gs", "古诗"},
    {"shici", "sc", "诗词"},
    {"wenyanwen", "wyw", "文言文"},
    {"mingzhu", "mz", "名著"},
    {"kewai", "kw", "课外"},
    {"zhangwo", "zw", "掌握"},
    {"shulian", "sl", "熟练"},
    {"gonggu", "gg", "巩固"},
    {"daka", "dk", "打卡"},
    {"aibinhaosi", "abhs", "艾宾浩斯"},
    {"xitong", "xt", "系统"},
    {"shezhi", "sz", "设置"},
    {"jiankong", "jk", "监控"},
    {"zhuomian", "zm", "桌面"},
    {"suoping", "sp", "锁屏"},
    {"wenjian", "wj", "文件"},
    {"wenjianjia", "wjj", "文件夹"},
    {"guanli", "gl", "管理"},
    {"zhongduan", "zd", "终端"},
    {"beifen", "bf", "备份"},
    {"huifu", "hf", "恢复"},
    {"wangluo", "wl", "网络"},
    {"wuxian", "wx", "无线"},
    {"wuxianwangluo", "wxwl", "无线网络"},
    {"redian", "rd", "热点"},
    {"mima", "mm", "密码"},
    {"lianjie", "lj", "连接"},
    {"duankai", "dk", "断开"},
    {"shuaxin", "sx", "刷新"},
    {"sousuo", "ss", "搜索"},
    {"qingkong", "qk", "清空"},
    {"queding", "qd", "确定"},
    {"quxiao", "qx", "取消"},
    {"baocun", "bc", "保存"},
    {"shanchu", "sc", "删除"},
    {"bianji", "bj", "编辑"},
    {"fuzhi", "fz", "复制"},
    {"zhantie", "zt", "粘贴"},
    {"jianqie", "jq", "剪切"},
    {"jiantieban", "jtb", "剪贴板"},
    {"tongzhi", "tz", "通知"},
    {"xiaoxi", "xx", "消息"},
    {"xinxi", "xx", "信息"},
    {"yinliang", "yl", "音量"},
    {"liangdu", "ld", "亮度"},
    {"shengdian", "sd", "省电"},
    {"xiumian", "xm", "休眠"},
    {"chongqi", "cq", "重启"},
    {"guanji", "gj", "关机"},
    {"kaiji", "kj", "开机"},
    {"lanya", "ly", "蓝牙"},
    {"dianchi", "dc", "电池"},
    {"dianliang", "dl", "电量"},
    {"chongdian", "cd", "充电"},
    {"cunchu", "cc", "存储"},
    {"neicun", "nc", "内存"},
    {"kongjian", "kj", "空间"},
    {"rongliang", "rl", "容量"},
    {"qingli", "ql", "清理"},
    {"gengxin", "gx", "更新"},
    {"shengji", "sj", "升级"},
    {"yingyong", "yy", "应用"},
    {"ruanjian", "rj", "软件"},
    {"yingjian", "yj", "硬件"},
    {"yinyue", "yy", "音乐"},
    {"shipin", "sp", "视频"},
    {"yinpin", "yp", "音频"},
    {"luyin", "ly", "录音"},
    {"luyinbi", "lyb", "录音笔"},
    {"jisuanqi", "jsq", "计算器"},
    {"shizhong", "sz", "时钟"},
    {"naozhong", "nz", "闹钟"},
    {"daojishi", "djs", "倒计时"},
    {"miaobiao", "mb", "秒表"},
    {"rili", "rl", "日历"},
    {"fanqiezhong", "fqz", "番茄钟"},
    {"yueduqi", "ydq", "阅读器"},
    {"beiwanglu", "bwl", "备忘录"},
    {"daiban", "db", "待办"},
    {"qingdan", "qd", "清单"},
    {"shuqian", "sq", "书签"},
    {"mulu", "ml", "目录"},
    {"zhangjie", "zj", "章节"},
    {"biaoti", "bt", "标题"},
    {"neirong", "nr", "内容"},
    {"xiangqing", "xq", "详情"},
    {"shuoming", "sm", "说明"},
    {"jieshao", "js", "介绍"},
    {"tishi", "ts", "提示"},
    {"jinggao", "jg", "警告"},
    {"cuowu", "cw", "错误"},
    {"yichang", "yc", "异常"},
    {"zhengchang", "zc", "正常"},
    {"zhuangtai", "zt", "状态"},
    {"jindu", "jd", "进度"},
    {"sudu", "sd", "速度"},
    {"anzhuang", "az", "安装"},
    {"xiezai", "xz", "卸载"},
    {"xiazai", "xz", "下载"},
    {"shangchuan", "sc", "上传"},
    {"tongbu", "tb", "同步"},
    {"daochu", "dc", "导出"},
    {"daoru", "dr", "导入"},
    {"xinjian", "xj", "新建"},
    {"chongmingming", "cmm", "重命名"},
    {"yidong", "yd", "移动"},
    {"fenxiang", "fx", "分享"},
    {"shoucang", "sc", "收藏"},
    {"zhiding", "zd", "置顶"},
    {"paixu", "px", "排序"},
    {"shaixuan", "sx", "筛选"},
    {"liebiao", "lb", "列表"},
    {"fanhui", "fh", "返回"},
    {"zhuye", "zy", "主页"},
    {"shouye", "sy", "首页"},
    {"caidan", "cd", "菜单"},
    {"xuanxiang", "xx", "选项"},
    {"kaiguan", "kg", "开关"},
    {"dakai", "dk", "打开"},
    {"guanbi", "gb", "关闭"},
    {"kaiqi", "kq", "开启"},
    {"tingzhi", "tz", "停止"},
    {"zanting", "zt", "暂停"},
    {"bofang", "bf", "播放"},
    {"zidong", "zd", "自动"},
    {"shoudong", "sd", "手动"},
    {"moren", "mr", "默认"},
    {"zidingyi", "zdy", "自定义"},
    {"yuyan", "yy", "语言"},
    {"zhongwen", "zw", "中文"},
    {"yingwen", "yw", "英文"},
    {"shurufa", "srf", "输入法"},
    {"pinyin", "py", "拼音"},
    {"jianpan", "jp", "键盘"},
    {"shouxie", "sx", "手写"},
    {"yuyin", "yy", "语音"},
    {"shibie", "sb", "识别"},
    {"paizhao", "pz", "拍照"},
    {"jietu", "jt", "截图"},
    {"tupian", "tp", "图片"},
    {"zhaopian", "zp", "照片"},
    {"wendang", "wd", "文档"},
    {"wenben", "wb", "文本"},
    {"ziti", "zt", "字体"},
    {"zihao", "zh", "字号"},
    {"zhuti", "zt", "主题"},
    {"shense", "ss", "深色"},
    {"qianse", "qs", "浅色"},
    {"huyan", "hy", "护眼"},
    {"yejian", "yj", "夜间"},
    {"moshi", "ms", "模式"},
    {"pingmu", "pm", "屏幕"},
    {"xianshi", "xs", "显示"},
    {"xuanzhuan", "xz", "旋转"},
    {"chukong", "ck", "触控"},
    {"shoushi", "ss", "手势"},
    {"zhendong", "zd", "震动"},
    {"jingyin", "jy", "静音"},
    {"yangshengqi", "ysq", "扬声器"},
    {"erji", "ej", "耳机"},
    {"maikefeng", "mkf", "麦克风"},
    {"shexiangtou", "sxt", "摄像头"},
    {"buguangdeng", "bgd", "补光灯"},
    {"xinhao", "xh", "信号"},
    {"liuliang", "ll", "流量"},
    {"luyouqi", "lyq", "路由器"},
    {"wangguan", "wg", "网关"},
    {"dizhi", "dz", "地址"},
    {"duankou", "dk", "端口"},
    {"daili", "dl", "代理"},
    {"fuwuqi", "fwq", "服务器"},
    {"kehuduan", "khd", "客户端"},
    {"zhanghao", "zh", "账号"},
    {"denglu", "dl", "登录"},
    {"tuichu", "tc", "退出"},
    {"zhuce", "zc", "注册"},
    {"yanzheng", "yz", "验证"},
    {"yanzhengma", "yzm", "验证码"},
    {"quanxian", "qx", "权限"},
    {"yinsi", "ys", "隐私"},
    {"jiami", "jm", "加密"},
    {"jiemi", "jm", "解密"},
    {"banben", "bb", "版本"},
    {"gujian", "gj", "固件"},
    {"shebei", "sb", "设备"},
    {"xinghao", "xh", "型号"},
    {"xuliehao", "xlh", "序列号"},
    {"rizhi", "rz", "日志"},
    {"tiaoshi", "ts", "调试"},
    {"ceshi", "cs", "测试"},
    {"xingneng", "xn", "性能"},
    {"zhenlv", "zl", "帧率"},
    {"gonghao", "gh", "功耗"},
    {"xuhang", "xh", "续航"},
    {"wendu", "wd", "温度"},
    {"chuliqi", "clq", "处理器"},
    {"xinpian", "xp", "芯片"},
    {"neihe", "nh", "内核"},
    {"qudong", "qd", "驱动"},
    {"jincheng", "jc", "进程"},
    {"xiancheng", "xc", "线程"},
    {"fuwu", "fw", "服务"},
    {"jiekou", "jk", "接口"},
    {"xieyi", "xy", "协议"},
    {"shuju", "sj", "数据"},
    {"shujuku", "sjk", "数据库"},
    {"huancun", "hc", "缓存"},
    {"zhuanhuan", "zh", "转换"},
    {"zonghe", "zh", "综合"},
    {"zuhe", "zh", "组合"},
    {"sheji", "sj", "设计"},
    {"kaifa", "kf", "开发"},
    {"biancheng", "bc", "编程"},
    {"daima", "dm", "代码"},
    {"suanfa", "sf", "算法"},
    {"chengxu", "cx", "程序"},
    {"rengongzhineng", "rgzn", "人工智能"},
    {"damoxing", "dmx", "大模型"},
    {"jiqixuexi", "jqxx", "机器学习"},
    {"shenduxuexi", "sdxx", "深度学习"},
    {"shenjingwangluo", "sjwl", "神经网络"},
    {"shouji", "sj", "手机"},
    {"shoujiredian", "sjrd", "手机热点"},
    {"diannao", "dn", "电脑"},
    {"pingban", "pb", "平板"},
    {"shoubiao", "sb", "手表"},
    {"dianshi", "ds", "电视"},
    {"keting", "kt", "客厅"},
    {"woshi", "ws", "卧室"},
    {"shufang", "sf", "书房"},
    {"sushe", "ss", "宿舍"},
    {"xuexiao", "xx", "学校"},
    {"jiaoshi", "js", "教室"},
    {"gongsi", "gs", "公司"},
    {"jiudian", "jd", "酒店"},
    {"daxue", "dx", "大学"},
    {"zhongxue", "zx", "中学"},
    {"gaozhong", "gz", "高中"},
    {"chuzhong", "cz", "初中"},
    {"xiaoxue", "xx", "小学"},
    {"tushuguan", "tsg", "图书馆"},
    {"shiyanshi", "sys", "实验室"},
    {"bangongshi", "bgs", "办公室"},
    {"huiyishi", "hys", "会议室"},
    {"shitang", "st", "食堂"},
    {"chaoshi", "cs", "超市"},
    {"yiyuan", "yy", "医院"},
    {"yinhang", "yh", "银行"},
    {"chezhan", "cz", "车站"},
    {"jichang", "jc", "机场"},
    {"ditie", "dt", "地铁"},
    {"gongjiao", "gj", "公交"},
    {"gaotie", "gt", "高铁"},
    {"feiji", "fj", "飞机"},
    {"huawei", "hw", "华为"},
    {"xiaomi", "xm", "小米"},
    {"pingguo", "pg", "苹果"},
    {"rongyao", "ry", "荣耀"},
    {"bili", "bl", "哔哩"},
    {"wangyi", "wy", "网易"},
    {"baidu", "bd", "百度"},
    {"guge", "gg", "谷歌"},
    {"weixin", "wx", "微信"},
    {"zhifubao", "zfb", "支付宝"},
    {"taobao", "tb", "淘宝"},
    {"jingdong", "jd", "京东"},
    {"douyin", "dy", "抖音"},
    {"weibo", "wb", "微博"},
    {"zhihu", "zh", "知乎"},
    {"douban", "db", "豆瓣"},
    {"tengxun", "tx", "腾讯"},
    {"ali", "al", "阿里"},
    {"zijie", "zj", "字节"},
    {"lianxiang", "lx", "联想"},
    {"sanxing", "sx", "三星"},
    {"suoni", "sn", "索尼"},
    {"weiruan", "wr", "微软"},
    {"zhongguo", "zg", "中国"},
    {"beijing", "bj", "北京"},
    {"shanghai", "sh", "上海"},
    {"guangzhou", "gz", "广州"},
    {"shenzhen", "sz", "深圳"},
    {"hangzhou", "hz", "杭州"},
    {"nanjing", "nj", "南京"},
    {"chengdu", "cd", "成都"},
    {"wuhan", "wh", "武汉"},
    {"xian", "xa", "西安"},
    {"chongqing", "cq", "重庆"},
    {"tianjin", "tj", "天津"},
    {"suzhou", "sz", "苏州"},
    {"xiamen", "xm", "厦门"},
    {"qingdao", "qd", "青岛"},
    {"xianggang", "xg", "香港"},
    {"taiwan", "tw", "台湾"},
    {"shijie", "sj", "世界"},
    {"guojia", "gj", "国家"},
    {"shehui", "sh", "社会"},
    {"wenhua", "wh", "文化"},
    {"jingji", "jj", "经济"},
    {"keji", "kj", "科技"},
    {"kexue", "kx", "科学"},
    {"jishu", "js", "技术"},
    {"jiaoyu", "jy", "教育"},
    {"ziran", "zr", "自然"},
    {"huanjing", "hj", "环境"},
    {"ziyuan", "zy", "资源"},
    {"nengyuan", "ny", "能源"},
    {"weilai", "wl", "未来"},
    {"shidai", "sd", "时代"},
    {"renmin", "rm", "人民"},
    {"zhengfu", "zf", "政府"},
    {"falv", "fl", "法律"},
    {"shichang", "sc", "市场"},
    {"chanpin", "cp", "产品"},
    {"zhiliang", "zl", "质量"},
    {"jiage", "jg", "价格"},
    {"chengben", "cb", "成本"},
    {"xiaolv", "xl", "效率"},
    {"gongju", "gj", "工具"},
    {"cailiao", "cl", "材料"},
    {"jiegou", "jg", "结构"},
    {"tezheng", "tz", "特征"},
    {"tedian", "td", "特点"},
    {"gongneng", "gn", "功能"},
    {"zuoyong", "zy", "作用"},
    {"yiyi", "yy", "意义"},
    {"jiazhi", "jz", "价值"},
    {"yuanze", "yz", "原则"},
    {"guize", "gz", "规则"},
    {"guilv", "gl", "规律"},
    {"xianxiang", "xx", "现象"},
    {"benzhi", "bz", "本质"},
    {"jichu", "jc", "基础"},
    {"hexin", "hx", "核心"},
    {"guanjian", "gj", "关键"},
    {"zhuyao", "zy", "主要"},
    {"jiben", "jb", "基本"},
    {"putong", "pt", "普通"},
    {"changjian", "cj", "常见"},
    {"zhuanye", "zy", "专业"},
    {"juti", "jt", "具体"},
    {"shiji", "sj", "实际"},
    {"zhijie", "zj", "直接"},
    {"wanquan", "wq", "完全"},
    {"chongfen", "cf", "充分"},
    {"heli", "hl", "合理"},
    {"zhengque", "zq", "正确"},
    {"zhunque", "zq", "准确"},
    {"mingque", "mq", "明确"},
    {"mingxian", "mx", "明显"},
    {"kuaisu", "ks", "快速"},
    {"gaoxiao", "gx", "高效"},
    {"wending", "wd", "稳定"},
    {"liuchang", "lc", "流畅"},
    {"qingxi", "qx", "清晰"},
    {"jianjie", "jj", "简洁"},
    {"meiguan", "mg", "美观"},
    {"shiyong", "sy", "实用"},
    {"kekao", "kk", "可靠"},
    {"mianfei", "mf", "免费"},
    {"lixian", "lx", "离线"},
    {"zaixian", "zx", "在线"},
    {"bendi", "bd", "本地"},
    {"yunduan", "yd", "云端"},
    {"quanju", "qj", "全局"},
    {"jubu", "jb", "局部"},
    {"shishi", "ss", "实时"},
    {"dingshi", "ds", "定时"},
    {"xunhuan", "xh", "循环"},
    {"suiji", "sj", "随机"},
    {"shunxu", "sx", "顺序"},
    {"daoxu", "dx", "倒序"},
    {"shengxu", "sx", "升序"},
    {"jiangxu", "jx", "降序"},
    {"shuxing", "sx", "属性"},
    {"canshu", "cs", "参数"},
    {"bianliang", "bl", "变量"},
    {"changliang", "cl", "常量"},
    {"leixing", "lx", "类型"},
    {"geshi", "gs", "格式"},
    {"bianma", "bm", "编码"},
    {"zifu", "zf", "字符"},
    {"shuzi", "sz", "数字"},
    {"zimu", "zm", "字母"},
    {"fuhao", "fh", "符号"},
    {"biaodian", "bd", "标点"},
    {"kongge", "kg", "空格"},
    {"huanhang", "hh", "换行"},
    {"huiche", "hc", "回车"},
    {"tuige", "tg", "退格"},
    {"quanxuan", "qx", "全选"},
    {"chexiao", "cx", "撤销"},
    {"chongzuo", "cz", "重做"},
    {"chazhao", "cz", "查找"},
    {"tihuan", "th", "替换"},
    {"charu", "cr", "插入"},
    {"zhuijia", "zj", "追加"},
    {"hebing", "hb", "合并"},
    {"chaifen", "cf", "拆分"},
    {"yasuo", "ys", "压缩"},
    {"jieya", "jy", "解压"},
    {"yulan", "yl", "预览"},
    {"dayin", "dy", "打印"},
    {"fasong", "fs", "发送"},
    {"jieshou", "js", "接收"},
    {"huifu", "hf", "回复"},
    {"zhuanfa", "zf", "转发"},
    {"pinglun", "pl", "评论"},
    {"dianzan", "dz", "点赞"},
    {"guanzhu", "gz", "关注"},
    {"tuijian", "tj", "推荐"},
    {"remen", "rm", "热门"},
    {"zuixin", "zx", "最新"},
    {"lishijilu", "lsjl", "历史记录"},
    {"shiyongshuoming", "sysm", "使用说明"},
    {"changjianwenti", "cjwt", "常见问题"},
    {"zhuyishixiang", "zysx", "注意事项"},
    {"lianxiwomen", "lxwm", "联系我们"},
};

#define PY_SYLLABLE_COUNT (sizeof(k_syllables) / sizeof(k_syllables[0]))
#define PY_PHRASE_COUNT   (sizeof(k_phrases) / sizeof(k_phrases[0]))
#define PY_MAX_INPUT      48u
#define PY_MAX_PREFIX_SYL 64u

/* ---------------- Pure-C Helpers (NO <ctype.h>) ---------------- */

static size_t py_normalize(const char *src, char *dst, size_t dst_sz) {
    if (!src || !dst || dst_sz < 2u) return 0;
    size_t len = 0;
    for (const char *p = src; *p != '\0'; p++) {
        char c = *p;
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        if (c < 'a' || c > 'z') {
            return 0;
        }
        if (len + 1u >= dst_sz) {
            return 0;
        }
        dst[len++] = c;
    }
    dst[len] = '\0';
    return len;
}

static size_t utf8_char_len(const char *s) {
    unsigned char b0 = (unsigned char)s[0];
    size_t clen = 1u;
    if (b0 == 0u) return 0;
    if ((b0 & 0x80u) == 0u) clen = 1u;
    else if ((b0 & 0xE0u) == 0xC0u) clen = 2u;
    else if ((b0 & 0xF0u) == 0xE0u) clen = 3u;
    else if ((b0 & 0xF8u) == 0xF0u) clen = 4u;
    for (size_t i = 1u; i < clen; i++) {
        if (((unsigned char)s[i] & 0xC0u) != 0x80u) return i;
    }
    return clen;
}

static size_t utf8_count_chars(const char *s) {
    size_t n = 0;
    while (*s != '\0') {
        size_t clen = utf8_char_len(s);
        if (clen == 0) break;
        s += clen;
        n++;
    }
    return n;
}

static bool py_add_cand(a7_pinyin_cand_t *out, size_t *count, size_t max_out,
                        const char *text, size_t text_len,
                        uint8_t consumed, bool is_phrase) {
    if (*count >= max_out || !text || text_len == 0 || text_len >= sizeof(out[0].text)) {
        return false;
    }
    for (size_t i = 0; i < *count; i++) {
        if (strlen(out[i].text) == text_len && memcmp(out[i].text, text, text_len) == 0) {
            return false;
        }
    }
    a7_pinyin_cand_t *dst = &out[*count];
    memcpy(dst->text, text, text_len);
    dst->text[text_len] = '\0';
    dst->consumed = consumed;
    dst->is_phrase = is_phrase;
    (*count)++;
    return true;
}

static void py_emit_syllable_chars(const py_syllable_t *syl, uint8_t consumed,
                                   a7_pinyin_cand_t *out, size_t *count, size_t max_out) {
    const char *p = syl->chars;
    while (*p != '\0' && *count < max_out) {
        size_t clen = utf8_char_len(p);
        if (clen == 0) break;
        (void)py_add_cand(out, count, max_out, p, clen, consumed, false);
        p += clen;
    }
}

static const py_syllable_t *py_find_syllable_n(const char *s, size_t len) {
    if (!s || len == 0 || len > 6u) return NULL;
    size_t lo = 0;
    size_t hi = PY_SYLLABLE_COUNT;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        const char *mpy = k_syllables[mid].py;
        int cmp = strncmp(mpy, s, len);
        if (cmp == 0) {
            if (mpy[len] == '\0') return &k_syllables[mid];
            hi = mid;
        } else if (cmp < 0) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return NULL;
}

/* Find half-open range [out_lo, out_hi) of syllables starting with prefix. */
static void py_find_prefix_range(const char *prefix, size_t len,
                                 size_t *out_lo, size_t *out_hi) {
    size_t lo = 0;
    size_t hi = PY_SYLLABLE_COUNT;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (strncmp(k_syllables[mid].py, prefix, len) < 0) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    size_t start = lo;
    hi = PY_SYLLABLE_COUNT;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (strncmp(k_syllables[mid].py, prefix, len) <= 0) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    *out_lo = start;
    *out_hi = lo;
}

static void py_emit_prefix_syllables(size_t lo, size_t hi, size_t exact_idx,
                                     uint8_t consumed, a7_pinyin_cand_t *out,
                                     size_t *count, size_t max_out) {
    uint16_t idxs[PY_MAX_PREFIX_SYL];
    const char *cursors[PY_MAX_PREFIX_SYL];
    size_t n = 0;

    for (size_t i = lo; i < hi && n < PY_MAX_PREFIX_SYL; i++) {
        if (i == exact_idx) continue;
        idxs[n++] = (uint16_t)i;
    }
    if (n == 0) return;

    /* Insertion sort matching syllables by frequency weight descending. */
    for (size_t i = 1u; i < n; i++) {
        uint16_t key = idxs[i];
        uint8_t kw = k_syllables[key].weight;
        size_t j = i;
        while (j > 0 && k_syllables[idxs[j - 1u]].weight < kw) {
            idxs[j] = idxs[j - 1u];
            j--;
        }
        idxs[j] = key;
    }

    for (size_t i = 0; i < n; i++) {
        cursors[i] = k_syllables[idxs[i]].chars;
    }

    /* Round-robin across weighted syllables so top chars appear first. */
    while (*count < max_out) {
        bool progressed = false;
        for (size_t i = 0; i < n && *count < max_out; i++) {
            const char *p = cursors[i];
            if (*p == '\0') continue;
            size_t clen = utf8_char_len(p);
            if (clen == 0) {
                cursors[i] = "";
                continue;
            }
            (void)py_add_cand(out, count, max_out, p, clen, consumed, false);
            cursors[i] = p + clen;
            progressed = true;
        }
        if (!progressed) break;
    }
}

/* ---------------- Public API ---------------- */

bool a7_pinyin_is_syllable(const char *s) {
    char norm[16];
    size_t len = py_normalize(s, norm, sizeof(norm));
    if (len == 0 || len > 6u) return false;
    return py_find_syllable_n(norm, len) != NULL;
}

size_t a7_pinyin_query(const char *pinyin, a7_pinyin_cand_t *out, size_t max_out) {
    if (!pinyin || !out || max_out == 0) return 0;

    char norm[PY_MAX_INPUT + 1u];
    size_t len = py_normalize(pinyin, norm, sizeof(norm));
    if (len == 0) return 0;

    size_t count = 0;
    uint8_t full_consumed = (uint8_t)len;

    const py_syllable_t *exact_syl = py_find_syllable_n(norm, len);
    size_t exact_idx = exact_syl ? (size_t)(exact_syl - k_syllables) : PY_SYLLABLE_COUNT;
    size_t pref_lo = 0;
    size_t pref_hi = 0;
    if (len <= 6u) {
        py_find_prefix_range(norm, len, &pref_lo, &pref_hi);
    }
    bool has_prefix_syl = (pref_hi > pref_lo) &&
                          !(pref_hi == pref_lo + 1u && pref_lo == exact_idx);

    /* Tier 1: Exact full-input phrase matches */
    for (size_t i = 0; i < PY_PHRASE_COUNT && count < max_out; i++) {
        if (strcmp(k_phrases[i].py, norm) == 0) {
            (void)py_add_cand(out, &count, max_out,
                              k_phrases[i].text, strlen(k_phrases[i].text),
                              full_consumed, true);
        }
    }

    /* Tier 2: Prefix / initials phrase matches (for multi-letter non-exact-syllable inputs) */
    if (len >= 2u && !exact_syl && count < max_out) {
        /* When input is also a syllable prefix (e.g. "zh", "ch", "sh"), reserve
         * room so Tier 4 prefix-syllable characters always appear alongside initials. */
        size_t tier2_limit = max_out;
        if (has_prefix_syl) {
            size_t cap = max_out / 3u;
            if (cap < 2u) cap = (max_out > 1u) ? 1u : 0u;
            if (cap > 4u) cap = 4u;
            tier2_limit = (count + cap < max_out) ? (count + cap) : max_out;
        }

        /* 2a: Exact initials match (e.g. "nh" -> "你好", "xx" -> "学习", "sx" -> "数学") */
        for (size_t i = 0; i < PY_PHRASE_COUNT && count < tier2_limit; i++) {
            if (strcmp(k_phrases[i].init, norm) == 0) {
                (void)py_add_cand(out, &count, max_out,
                                  k_phrases[i].text, strlen(k_phrases[i].text),
                                  full_consumed, true);
            }
        }

        /* 2b: Full-pinyin prefix match (e.g. "nih" -> "你好", "cuotib" -> "错题本") */
        if (len >= 3u) {
            for (size_t i = 0; i < PY_PHRASE_COUNT && count < tier2_limit; i++) {
                if (strncmp(k_phrases[i].py, norm, len) == 0 &&
                    k_phrases[i].py[len] != '\0') {
                    (void)py_add_cand(out, &count, max_out,
                                      k_phrases[i].text, strlen(k_phrases[i].text),
                                      full_consumed, true);
                }
            }
        }

        /* 2c: Initials prefix match (e.g. "ct" -> "错题本", "rgz" -> "人工智能") */
        if (!has_prefix_syl) {
            for (size_t i = 0; i < PY_PHRASE_COUNT && count < tier2_limit; i++) {
                if (strncmp(k_phrases[i].init, norm, len) == 0 &&
                    k_phrases[i].init[len] != '\0') {
                    (void)py_add_cand(out, &count, max_out,
                                      k_phrases[i].text, strlen(k_phrases[i].text),
                                      full_consumed, true);
                }
            }
        }
    }

    /* Tier 3: Exact full-syllable single characters (frequency-ordered) */
    if (exact_syl && count < max_out) {
        py_emit_syllable_chars(exact_syl, full_consumed, out, &count, max_out);
    }

    /* Tier 4: Prefix-syllable characters (e.g. "zh" -> "中/这/知/主/只/真/正...") */
    if (has_prefix_syl && count < max_out) {
        py_emit_prefix_syllables(pref_lo, pref_hi, exact_idx, full_consumed,
                                 out, &count, max_out);
    }

    /* Tier 5: Longest leading valid syllable characters (e.g. "nihao" -> "你", consumed=2) */
    if (!exact_syl && len >= 2u && count < max_out) {
        size_t max_plen = (len - 1u < 6u) ? (len - 1u) : 6u;
        for (size_t plen = max_plen; plen >= 1u; plen--) {
            const py_syllable_t *lead = py_find_syllable_n(norm, plen);
            if (lead) {
                py_emit_syllable_chars(lead, (uint8_t)plen, out, &count, max_out);
                break;
            }
        }
    }

    /* Secondary fallback: if exact single syllable had spare slots, add matching prefix phrases */
    if (exact_syl && len >= 2u && count < max_out) {
        for (size_t i = 0; i < PY_PHRASE_COUNT && count < max_out; i++) {
            if (strncmp(k_phrases[i].py, norm, len) == 0 &&
                k_phrases[i].py[len] != '\0') {
                (void)py_add_cand(out, &count, max_out,
                                  k_phrases[i].text, strlen(k_phrases[i].text),
                                  full_consumed, true);
            }
        }
    }

    return count;
}

size_t a7_pinyin_associate(const char *prev_utf8, a7_pinyin_cand_t *out, size_t max_out) {
    if (!prev_utf8 || prev_utf8[0] == '\0' || !out || max_out == 0) return 0;

    size_t prev_len = strlen(prev_utf8);
    const char *last_ch = NULL;
    size_t last_len = 0;

    const char *p = prev_utf8;
    while (*p != '\0') {
        size_t clen = utf8_char_len(p);
        if (clen == 0) break;
        last_ch = p;
        last_len = clen;
        p += clen;
    }
    if (!last_ch || last_len == 0) return 0;

    size_t count = 0;

    /* Pass 1: Multi-char full prefix continuation (e.g. "错题" -> "本", "词典" -> "笔") */
    if (prev_len > last_len) {
        for (size_t i = 0; i < PY_PHRASE_COUNT && count < max_out; i++) {
            const char *txt = k_phrases[i].text;
            size_t tlen = strlen(txt);
            if (tlen > prev_len && memcmp(txt, prev_utf8, prev_len) == 0) {
                const char *suf = txt + prev_len;
                size_t slen = tlen - prev_len;
                (void)py_add_cand(out, &count, max_out, suf, slen,
                                  0u, utf8_count_chars(suf) > 1u);
            }
        }
    }

    /* Pass 2: Last-character follow-up suffixes (e.g. "学" -> "习", "生", "校") */
    for (size_t i = 0; i < PY_PHRASE_COUNT && count < max_out; i++) {
        const char *txt = k_phrases[i].text;
        size_t tlen = strlen(txt);
        if (tlen > last_len && memcmp(txt, last_ch, last_len) == 0) {
            const char *suf = txt + last_len;
            size_t slen = tlen - last_len;
            (void)py_add_cand(out, &count, max_out, suf, slen,
                              0u, utf8_count_chars(suf) > 1u);
        }
    }

    return count;
}
