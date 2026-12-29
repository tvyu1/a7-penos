/*
 * A7-PenOS Built-in Offline English-Chinese Dictionary Engine (Pure C11)
 *
 * Strictly zero <ctype.h> usage to avoid uClibc-ng __ctype_b_loc link issues.
 * Built-in static lexicon is strictly sorted in lowercase ASCII order for O(log N) lookup.
 */
#include "a7os/dict.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *word;
    const char *phonetic;
    const char *pos;
    const char *meaning;
    const char *example;
} dict_static_t;

typedef struct {
    const char *form;
    const char *lemma;
} dict_irreg_t;

static inline bool is_ascii_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static inline char to_ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static inline bool is_ascii_space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline bool is_trim_punct(char c) {
    return is_ascii_space(c) || c == '.' || c == ',' || c == '!' || c == '?' ||
           c == ';' || c == ':' || c == '"' || c == '\'' || c == '(' || c == ')' ||
           c == '[' || c == ']' || c == '{' || c == '}' || c == '<' || c == '>' ||
           c == '/' || c == '\\';
}

static void copy_str(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool normalize_query(const char *src, char *out, size_t out_sz) {
    if (!src || !out || out_sz < 2) return false;
    size_t len = strlen(src);
    size_t s = 0;
    while (s < len && is_trim_punct(src[s])) s++;
    size_t e = len;
    while (e > s && is_trim_punct(src[e - 1])) e--;
    if (e <= s) return false;

    size_t w = 0;
    for (size_t i = s; i < e && w + 1 < out_sz; i++) {
        char c = src[i];
        if (is_ascii_alpha(c) || (c >= '0' && c <= '9') || c == '-' || c == '\'') {
            out[w++] = to_ascii_lower(c);
        } else {
            return false;
        }
    }
    out[w] = '\0';
    return w > 0;
}

/* Strictly sorted (lowercase ASCII) high-frequency K12 / CET / STEM / daily lexicon */
static const dict_static_t k_builtin_dict[] = {
    {"ability",      "/əˈbɪl.ə.ti/",     "n.",      "能力；才能",                     "She has the ability to solve hard problems."},
    {"able",         "/ˈeɪ.bəl/",        "adj.",    "能够的；有能力的",               "We are able to finish it today."},
    {"about",        "/əˈbaʊt/",         "prep.",   "关于；大约",                     "Tell me about your school."},
    {"above",        "/əˈbʌv/",          "prep.",   "在……之上；超过",                 "The plane flew above the clouds."},
    {"abroad",       "/əˈbrɔːd/",        "adv.",    "在国外；到国外",                 "He plans to study abroad."},
    {"absent",       "/ˈæb.sənt/",       "adj.",    "缺席的；缺乏的",                 "Nobody was absent from class."},
    {"absolute",     "/ˈæb.sə.luːt/",    "adj.",    "绝对的；完全的",                 "Absolute value is always non-negative."},
    {"absorb",       "/əbˈzɔːrb/",       "v.",      "吸收；吸引（注意力）",           "Plants absorb sunlight and water."},
    {"abstract",     "/ˈæb.strækt/",     "adj./n.", "抽象的；摘要",                   "Math deals with abstract concepts."},
    {"academic",     "/ˌæk.əˈdem.ɪk/",   "adj.",    "学术的；学业的",                 "Academic honesty matters most."},
    {"accelerate",   "/əkˈsel.ə.reɪt/",  "v.",      "加速；促进",                     "Gravity accelerates falling objects."},
    {"accept",       "/əkˈsept/",        "v.",      "接受；承认",                     "Please accept my sincere thanks."},
    {"access",       "/ˈæk.ses/",        "n./v.",   "入口；访问；获取",               "Students have access to the library."},
    {"accident",     "/ˈæk.sɪ.dənt/",    "n.",      "事故；意外",                     "I met an old friend by accident."},
    {"accomplish",   "/əˈkɑːm.plɪʃ/",    "v.",      "完成；实现",                     "We accomplished the task on time."},
    {"account",      "/əˈkaʊnt/",        "n./v.",   "账户；解释；占（比例）",         "Take every factor into account."},
    {"accurate",     "/ˈæk.jər.ət/",     "adj.",    "准确的；精确的",                 "Keep an accurate record of data."},
    {"achieve",      "/əˈtʃiːv/",        "v.",      "达到；取得；实现",               "Hard work helps you achieve goals."},
    {"acid",         "/ˈæs.ɪd/",         "n./adj.", "酸；酸性的",                     "Lemon juice contains citric acid."},
    {"acquire",      "/əˈkwaɪər/",       "v.",      "获得；学到",                     "Children acquire languages quickly."},
    {"across",       "/əˈkrɔːs/",        "prep.",   "穿过；横过；在……对面",           "Walk across the bridge carefully."},
    {"act",          "/ækt/",            "v./n.",   "行动；表演；行为",               "Think twice before you act."},
    {"action",       "/ˈæk.ʃən/",        "n.",      "行动；作用",                     "Actions speak louder than words."},
    {"active",       "/ˈæk.tɪv/",        "adj.",    "积极的；活跃的；主动的",         "Stay active during class discussion."},
    {"activity",     "/ækˈtɪv.ə.ti/",    "n.",      "活动；活力",                     "Outdoor activities keep us healthy."},
    {"actual",       "/ˈæk.tʃu.əl/",     "adj.",    "实际的；真实的",                 "The actual cost was lower."},
    {"adapt",        "/əˈdæpt/",         "v.",      "适应；改编",                     "Species adapt to new environments."},
    {"add",          "/æd/",             "v.",      "增加；相加；补充说",             "Add two numbers together."},
    {"addition",     "/əˈdɪʃ.ən/",       "n.",      "加法；增加物",                   "In addition, review your notes."},
    {"address",      "/əˈdres/",         "n./v.",   "地址；演讲；解决",               "We must address this issue soon."},
    {"adjust",       "/əˈdʒʌst/",        "v.",      "调整；校准；适应",               "Adjust the screen brightness."},
    {"admit",        "/ədˈmɪt/",         "v.",      "承认；准许进入",                 "He admitted his mistake honestly."},
    {"adopt",        "/əˈdɑːpt/",        "v.",      "采用；收养",                     "They adopted a new learning method."},
    {"advance",      "/ədˈvæns/",        "v./n.",   "前进；进展；提前",               "Book the tickets in advance."},
    {"advantage",    "/ədˈvæn.tɪdʒ/",    "n.",      "优势；好处",                     "Practice gives you an advantage."},
    {"adventure",    "/ədˈven.tʃər/",    "n.",      "冒险；奇遇",                     "Reading is an adventure of the mind."},
    {"advice",       "/ədˈvaɪs/",        "n.",      "建议；忠告",                     "Take your teacher's advice."},
    {"affect",       "/əˈfekt/",         "v.",      "影响；感动",                     "Sleep directly affects memory."},
    {"afford",       "/əˈfɔːrd/",        "v.",      "负担得起；抽得出（时间）",       "We cannot afford to waste time."},
    {"afraid",       "/əˈfreɪd/",        "adj.",    "害怕的；担心的",                 "Don't be afraid to ask questions."},
    {"after",        "/ˈæf.tər/",        "prep.",   "在……之后",                       "Review notes right after class."},
    {"again",        "/əˈɡen/",          "adv.",    "再一次；又",                     "Try again and you will succeed."},
    {"against",      "/əˈɡenst/",        "prep.",   "反对；靠着；对比",               "Never give up against difficulties."},
    {"age",          "/eɪdʒ/",           "n.",      "年龄；时代",                     "We live in the information age."},
    {"agent",        "/ˈeɪ.dʒənt/",      "n.",      "代理人；试剂；智能体",           "The AI agent assists with study."},
    {"agree",        "/əˈɡriː/",         "v.",      "同意；赞成；一致",               "I completely agree with you."},
    {"ahead",        "/əˈhed/",          "adv.",    "在前面；提前",                   "Plan ahead for final exams."},
    {"aim",          "/eɪm/",            "n./v.",   "目标；瞄准；旨在",               "Aim high and work steadily."},
    {"air",          "/er/",             "n.",      "空气；大气",                     "Fresh air refreshes the brain."},
    {"algorithm",    "/ˈæl.ɡə.rɪð.əm/",  "n.",      "算法",                           "This algorithm runs in linear time."},
    {"all",          "/ɔːl/",            "det.",    "全部的；所有的",                 "All students passed the exam."},
    {"allow",        "/əˈlaʊ/",          "v.",      "允许；准许",                     "This mode allows multi-line scan."},
    {"almost",       "/ˈɔːl.moʊst/",     "adv.",    "几乎；差不多",                   "The homework is almost done."},
    {"alone",        "/əˈloʊn/",         "adj./adv.","独自的；单独地",                "He solved the puzzle alone."},
    {"along",        "/əˈlɔːŋ/",         "prep.",   "沿着；顺着",                     "Walk along the river bank."},
    {"already",      "/ɔːlˈred.i/",      "adv.",    "已经；早已",                     "She has already finished reading."},
    {"also",         "/ˈɔːl.soʊ/",       "adv.",    "也；而且",                       "It also supports offline search."},
    {"alter",        "/ˈɔːl.tər/",       "v.",      "改变；修改",                     "Heat can alter the structure."},
    {"alternative",  "/ɔːlˈtɜːr.nə.tɪv/","n./adj.", "替代品；可供选择的",             "Find an alternative solution."},
    {"although",     "/ɔːlˈðoʊ/",        "conj.",   "虽然；尽管",                     "Although tired, he kept studying."},
    {"always",       "/ˈɔːl.weɪz/",      "adv.",    "总是；始终",                     "Always double-check your units."},
    {"amaze",        "/əˈmeɪz/",         "v.",      "使惊奇；使惊叹",                 "Her progress amazed everyone."},
    {"amount",       "/əˈmaʊnt/",        "n./v.",   "数量；总额；总计",               "A large amount of data was saved."},
    {"analyse",      "/ˈæn.ə.laɪz/",     "v.",      "分析；解析（英式）",             "Analyse the sentence structure."},
    {"analysis",     "/əˈnæl.ə.sɪs/",    "n.",      "分析；解析",                     "Error analysis prevents repetition."},
    {"analyze",      "/ˈæn.ə.laɪz/",     "v.",      "分析；解析（美式）",             "Analyze the graph carefully."},
    {"ancient",      "/ˈeɪn.ʃənt/",      "adj.",    "古代的；古老的",                 "Ancient poetry is rich in imagery."},
    {"angle",        "/ˈæŋ.ɡəl/",        "n.",      "角；角度；视角",                 "A right angle measures 90 degrees."},
    {"animal",       "/ˈæn.ɪ.məl/",      "n.",      "动物",                           "Protect wild animals and habitats."},
    {"announce",     "/əˈnaʊns/",        "v.",      "宣布；通告",                     "Results will be announced tomorrow."},
    {"annual",       "/ˈæn.ju.əl/",      "adj.",    "每年的；年度的",                 "The school holds an annual fair."},
    {"another",      "/əˈnʌð.ər/",       "det.",    "另一个；又一",                   "Let us try another approach."},
    {"answer",       "/ˈæn.sər/",        "n./v.",   "答案；回答",                     "Check your answer step by step."},
    {"anxious",      "/ˈæŋk.ʃəs/",       "adj.",    "焦虑的；渴望的",                 "Stay calm rather than anxious."},
    {"any",          "/ˈen.i/",          "det.",    "任何的；一些",                   "Do you have any questions?"},
    {"apart",        "/əˈpɑːrt/",        "adv.",    "分开；相距；除外",               "Tell the two concepts apart."},
    {"appear",       "/əˈpɪr/",          "v.",      "出现；似乎；显得",               "New stars appear at dusk."},
    {"apple",        "/ˈæp.əl/",         "n.",      "苹果",                           "An apple fell near Newton."},
    {"application",  "/ˌæp.lɪˈkeɪ.ʃən/", "n.",      "应用；应用程序；申请",           "Physics has many real applications."},
    {"apply",        "/əˈplaɪ/",         "v.",      "应用；申请；适用",               "Apply the formula to this case."},
    {"approach",     "/əˈproʊtʃ/",       "v./n.",   "接近；方法；途径",               "Use a systematic approach."},
    {"appropriate",  "/əˈproʊ.pri.ət/",  "adj.",    "恰当的；合适的",                 "Choose the appropriate tense."},
    {"approve",      "/əˈpruːv/",        "v.",      "批准；赞成",                     "The committee approved the plan."},
    {"approximate",  "/əˈprɑːk.sə.mət/", "adj./v.", "近似的；大约",                   "Pi is approximately 3.14159."},
    {"area",         "/ˈer.i.ə/",        "n.",      "面积；区域；领域",               "Find the area of the triangle."},
    {"argue",        "/ˈɑːr.ɡjuː/",      "v.",      "争论；论证；主张",               "The author argues for clean energy."},
    {"argument",     "/ˈɑːr.ɡjə.mənt/",  "n.",      "论点；论据；争论",               "Support your argument with facts."},
    {"arise",        "/əˈraɪz/",         "v.",      "出现；产生；起身",               "New challenges arise every day."},
    {"around",       "/əˈraʊnd/",        "prep.",   "围绕；在……周围；大约",           "Earth orbits around the Sun."},
    {"arrange",      "/əˈreɪndʒ/",       "v.",      "安排；整理；排列",               "Arrange the terms in order."},
    {"arrive",       "/əˈraɪv/",         "v.",      "到达；抵达",                     "The train arrived on schedule."},
    {"art",          "/ɑːrt/",           "n.",      "艺术；美术；技巧",               "Mathematics has its own art."},
    {"article",      "/ˈɑːr.tɪ.kəl/",    "n.",      "文章；论文；冠词",               "Read one English article daily."},
    {"artificial",   "/ˌɑːr.tɪˈfɪʃ.əl/", "adj.",    "人工的；人造的",                 "Artificial intelligence aids study."},
    {"ask",          "/æsk/",            "v.",      "问；请求；要求",                 "Ask for help when stuck."},
    {"aspect",       "/ˈæs.pekt/",       "n.",      "方面；层面；外貌",               "Consider every aspect of the issue."},
    {"assess",       "/əˈses/",          "v.",      "评估；评定",                     "Quizzes help assess mastery."},
    {"assign",       "/əˈsaɪn/",         "v.",      "分配；布置（作业）",             "Assign a value to variable x."},
    {"assist",       "/əˈsɪst/",         "v.",      "协助；帮助",                     "This tool assists reading."},
    {"associate",    "/əˈsoʊ.si.eɪt/",   "v./n.",   "联想；关联；同事",               "Associate words with contexts."},
    {"assume",       "/əˈsuːm/",         "v.",      "假设；假定；承担",               "Assume x is a positive integer."},
    {"atmosphere",   "/ˈæt.mə.sfɪr/",    "n.",      "大气层；气氛",                   "Earth's atmosphere shields life."},
    {"atom",         "/ˈæt.əm/",         "n.",      "原子",                           "Water consists of H and O atoms."},
    {"attach",       "/əˈtætʃ/",         "v.",      "附上；贴上；重视",               "Attach a diagram to your note."},
    {"attempt",      "/əˈtempt/",        "v./n.",   "尝试；企图",                     "Make an attempt before peaking."},
    {"attend",       "/əˈtend/",         "v.",      "参加；出席；照料",               "Attend lectures with focus."},
    {"attention",    "/əˈten.ʃən/",      "n.",      "注意力；关注",                   "Pay attention to negative signs."},
    {"attitude",     "/ˈæt.ə.tuːd/",     "n.",      "态度；看法",                     "A positive attitude builds growth."},
    {"attract",      "/əˈtrækt/",        "v.",      "吸引；引起",                     "Opposite magnetic poles attract."},
    {"audience",     "/ˈɔː.di.əns/",     "n.",      "观众；听众；读者",               "Know your target audience."},
    {"author",       "/ˈɔː.θər/",        "n.",      "作者；作家",                     "What is the author's main claim?"},
    {"authority",    "/əˈθɔːr.ə.ti/",    "n.",      "权威；当局；权限",               "Cite an authoritative source."},
    {"automatic",    "/ˌɔː.təˈmæt.ɪk/",  "adj.",    "自动的；无意识的",               "Automatic stitching saves time."},
    {"available",    "/əˈveɪ.lə.bəl/",   "adj.",    "可用的；可获得的；有空的",       "Offline dictionary is always available."},
    {"average",      "/ˈæv.ər.ɪdʒ/",     "n./adj.", "平均值；平均的",                 "Calculate the average speed."},
    {"avoid",        "/əˈvɔɪd/",         "v.",      "避免；避开",                     "Avoid careless arithmetic errors."},
    {"aware",        "/əˈwer/",          "adj.",    "意识到的；知道的",               "Be aware of edge cases."},
    {"away",         "/əˈweɪ/",          "adv.",    "离开；远离",                     "Put distractions away while studying."},
    {"axis",         "/ˈæk.sɪs/",        "n.",      "轴；坐标轴",                     "Plot time on the horizontal axis."},
    {"back",         "/bæk/",            "n./adv.", "背面；返回；向后",               "Swipe to go back to home."},
    {"background",   "/ˈbæk.ɡraʊnd/",    "n.",      "背景；经历",                     "Read the historical background."},
    {"bad",          "/bæd/",            "adj.",    "坏的；糟糕的；严重的",           "A bad habit takes effort to break."},
    {"balance",      "/ˈbæl.əns/",       "n./v.",   "平衡；余额；使平衡",             "Balance the chemical equation."},
    {"band",         "/bænd/",           "n.",      "频带；乐队；带子",               "Wi-Fi uses the 2.4 GHz band."},
    {"bank",         "/bæŋk/",           "n.",      "银行；河岸；库",                 "Build a strong question bank."},
    {"bar",          "/bɑːr/",           "n.",      "条；柱状图；障碍",               "Compare values with a bar chart."},
    {"base",         "/beɪs/",           "n./v.",   "底边；基础；碱；基于",           "Area equals half base times height."},
    {"basic",        "/ˈbeɪ.sɪk/",       "adj.",    "基本的；基础的",                 "Master the basic definitions first."},
    {"basis",        "/ˈbeɪ.sɪs/",       "n.",      "基础；依据",                     "Review vocabulary on a daily basis."},
    {"battery",      "/ˈbæt.ər.i/",      "n.",      "电池；蓄电池",                   "Low battery mode saves power."},
    {"be",           "/biː/",            "v.",      "是；存在；成为",                 "To be or not to be."},
    {"bear",         "/ber/",            "v./n.",   "忍受；承受；熊",                 "Bear this rule in mind."},
    {"beat",         "/biːt/",           "v./n.",   "打败；跳动；节拍",               "The heart beats steadily."},
    {"beautiful",    "/ˈbjuː.tə.fəl/",   "adj.",    "美丽的；优美的",                 "Euler's identity is beautiful."},
    {"because",      "/bɪˈkɔːz/",        "conj.",   "因为",                           "It floats because density is lower."},
    {"become",       "/bɪˈkʌm/",         "v.",      "变成；成为",                     "Practice makes skills become natural."},
    {"before",       "/bɪˈfɔːr/",        "prep.",   "在……之前",                       "Preview before class starts."},
    {"begin",        "/bɪˈɡɪn/",         "v.",      "开始；着手",                     "Begin with the easiest problem."},
    {"behave",       "/bɪˈheɪv/",        "v.",      "表现；行为举止",                 "How do gases behave under pressure?"},
    {"behavior",     "/bɪˈheɪ.vjər/",    "n.",      "行为；举止；特性",               "Observe the function's behavior."},
    {"behind",       "/bɪˈhaɪnd/",       "prep.",   "在……后面；落后于",               "Understand the logic behind it."},
    {"believe",      "/bɪˈliːv/",        "v.",      "相信；认为",                     "Believe in steady improvement."},
    {"belong",       "/bɪˈlɔːŋ/",        "v.",      "属于；归属",                     "This element belongs to set A."},
    {"below",        "/bɪˈloʊ/",         "prep.",   "在……下面；低于",                 "Temperature dropped below zero."},
    {"benefit",      "/ˈben.ə.fɪt/",     "n./v.",   "益处；好处；有益于",             "Daily reading benefits writing."},
    {"beside",       "/bɪˈsaɪd/",        "prep.",   "在……旁边",                       "Keep a notebook beside you."},
    {"between",      "/bɪˈtwiːn/",       "prep.",   "在（两者）之间",                 "Find the distance between points."},
    {"beyond",       "/bɪˈjɑːnd/",       "prep.",   "超出；在……之外",                 "Curiosity goes beyond textbooks."},
    {"big",          "/bɪɡ/",            "adj.",    "大的；重要的",                   "Break big tasks into small steps."},
    {"biology",      "/baɪˈɑː.lə.dʒi/",  "n.",      "生物学",                         "Cells are the unit of biology."},
    {"bird",         "/bɜːrd/",          "n.",      "鸟；禽",                         "The early bird catches the worm."},
    {"bit",          "/bɪt/",            "n.",      "一点；比特（二进制位）",         "A byte contains eight bits."},
    {"black",        "/blæk/",           "adj./n.", "黑色的；黑色",                   "Black ink contrasts with white paper."},
    {"block",        "/blɑːk/",          "n./v.",   "块；街区；阻塞",                 "Text blocks align cleanly."},
    {"blood",        "/blʌd/",           "n.",      "血液；血统",                     "Blood carries oxygen to tissues."},
    {"blue",         "/bluː/",           "adj./n.", "蓝色的；忧郁的",                 "Sky scatters short blue light."},
    {"board",        "/bɔːrd/",          "n./v.",   "板；黑板；董事会；登机",         "Copy the formula from the board."},
    {"body",         "/ˈbɑː.di/",        "n.",      "身体；物体；正文",               "A rigid body keeps its shape."},
    {"book",         "/bʊk/",            "n./v.",   "书；书籍；预订",                 "Open your mistake book to review."},
    {"border",       "/ˈbɔːr.dər/",      "n./v.",   "边界；边框；毗邻",               "Trim the dark border automatically."},
    {"both",         "/boʊθ/",           "det.",    "两者都；双方的",                 "Check both sides of the equation."},
    {"bottom",       "/ˈbɑː.təm/",       "n.",      "底部；末端",                     "Scroll to the bottom of the page."},
    {"bound",        "/baʊnd/",          "n./adj.", "界限；受约束的；必然的",         "Find the upper bound of f(x)."},
    {"box",          "/bɑːks/",          "n.",      "盒子；方框",                     "Draw a bounding box around text."},
    {"brain",        "/breɪn/",          "n.",      "大脑；智力",                     "Sleep consolidates brain memory."},
    {"branch",       "/bræntʃ/",         "n./v.",   "分支；树枝；部门",               "Algebra is a branch of math."},
    {"break",        "/breɪk/",          "v./n.",   "打破；中断；休息",               "Take a 5-minute Pomodoro break."},
    {"brief",        "/briːf/",          "adj./n.", "简短的；简洁的；摘要",           "Write a brief summary of chapter 1."},
    {"bright",       "/braɪt/",          "adj.",    "明亮的；聪明的",                 "A bright LED illuminates the scan."},
    {"bring",        "/brɪŋ/",           "v.",      "带来；引起",                     "New tools bring higher efficiency."},
    {"broad",        "/brɔːd/",          "adj.",    "宽广的；广泛的",                 "Build a broad vocabulary base."},
    {"build",        "/bɪld/",           "v./n.",   "建造；构建；体型",               "Build strong habits step by step."},
    {"burn",         "/bɜːrn/",          "v./n.",   "燃烧；烧伤",                     "Hydrogen burns cleanly in oxygen."},
    {"business",     "/ˈbɪz.nəs/",       "n.",      "商业；事务；企业",               "Small businesses adopt AI quickly."},
    {"busy",         "/ˈbɪz.i/",         "adj.",    "忙碌的；繁忙的",                 "Stay focused even on busy days."},
    {"button",       "/ˈbʌt.ən/",        "n.",      "按钮；纽扣",                     "Press the voice button to speak."},
    {"buy",          "/baɪ/",            "v.",      "购买",                           "Buy a reliable notebook."},
    {"calculate",    "/ˈkæl.kjə.leɪt/",  "v.",      "计算；估算",                     "Calculate the square root of 144."},
    {"call",         "/kɔːl/",           "v./n.",   "呼叫；称呼；调用",               "Call the API over HTTPS."},
    {"calm",         "/kɑːm/",           "adj./v.", "平静的；冷静的",                 "Stay calm during exams."},
    {"camera",       "/ˈkæm.rə/",        "n.",      "相机；摄像头",                   "The scan camera runs at 100 fps."},
    {"campaign",     "/kæmˈpeɪn/",       "n.",      "运动；活动；战役",               "A green campus campaign began."},
    {"can",          "/kæn/",            "v./n.",   "能；可以；罐头",                 "You can solve this equation."},
    {"cancel",       "/ˈkæn.səl/",       "v.",      "取消；约分；抵消",               "Common factors cancel out."},
    {"capable",      "/ˈkeɪ.pə.bəl/",    "adj.",    "有能力的；能干的",               "She is capable of independent study."},
    {"capacity",     "/kəˈpæs.ə.ti/",    "n.",      "容量；能力；电容",               "Check disk and battery capacity."},
    {"capital",      "/ˈkæp.ə.təl/",     "n./adj.", "首都；资本；大写的",             "Start sentences with a capital letter."},
    {"capture",      "/ˈkæp.tʃər/",      "v./n.",   "捕获；采集；拍摄",               "Capture clear text lines."},
    {"carbon",       "/ˈkɑːr.bən/",      "n.",      "碳",                             "Organic chemistry studies carbon."},
    {"card",         "/kɑːrd/",          "n.",      "卡片；单词卡",                   "Flip the flashcard to test recall."},
    {"care",         "/ker/",            "n./v.",   "关心；小心；照顾",               "Handle optical glass with care."},
    {"career",       "/kəˈrɪr/",         "n.",      "职业；生涯",                     "Lifelong learning shapes a career."},
    {"careful",      "/ˈker.fəl/",       "adj.",    "仔细的；小心的",                 "Read every word with careful focus."},
    {"carry",        "/ˈkær.i/",         "v.",      "携带；搬运；进位",               "Remember to carry the one."},
    {"case",         "/keɪs/",           "n.",      "情况；案例；箱子；大小写",       "Test every boundary case."},
    {"catch",        "/kætʃ/",           "v.",      "抓住；赶上；领会",               "Catch errors before submitting."},
    {"category",     "/ˈkæt.ə.ɡɔːr.i/",  "n.",      "类别；种类",                     "Filter notes by category."},
    {"cause",        "/kɔːz/",           "n./v.",   "原因；事业；导致",               "Distinguish cause from correlation."},
    {"cell",         "/sel/",            "n.",      "细胞；电池；单元格",             "Plant cells have a rigid wall."},
    {"center",       "/ˈsen.tər/",       "n./v.",   "中心；中央；居中",               "Find the center of the circle."},
    {"central",      "/ˈsen.trəl/",      "adj.",    "中心的；核心的",                 "Identify the central idea first."},
    {"century",      "/ˈsen.tʃər.i/",    "n.",      "世纪；百年",                     "Physics transformed the 20th century."},
    {"certain",      "/ˈsɜːr.tən/",      "adj.",    "确定的；某些",                   "Make certain the units match."},
    {"chain",        "/tʃeɪn/",          "n.",      "链条；一系列",                   "Apply the chain rule in calculus."},
    {"challenge",    "/ˈtʃæl.ɪndʒ/",     "n./v.",   "挑战；质疑",                     "Embrace every intellectual challenge."},
    {"chance",       "/tʃæns/",          "n.",      "机会；概率；可能性",             "Probability measures chance."},
    {"change",       "/tʃeɪndʒ/",        "v./n.",   "改变；变化；零钱",               "Rate of change is the derivative."},
    {"channel",      "/ˈtʃæn.əl/",       "n.",      "频道；通道；海峡",               "Audio plays on a mono channel."},
    {"chapter",      "/ˈtʃæp.tər/",      "n.",      "章；回；篇",                     "Summarize chapter three tonight."},
    {"character",    "/ˈkær.ək.tər/",    "n.",      "字符；性格；角色",               "UTF-8 encodes every character."},
    {"charge",       "/tʃɑːrdʒ/",        "n./v.",   "电荷；充电；费用；负责",         "Electrons carry negative charge."},
    {"chart",        "/tʃɑːrt/",         "n.",      "图表；流程图",                   "Read the chart axes carefully."},
    {"check",        "/tʃek/",           "v./n.",   "检查；核对；支票",               "Check your result by substitution."},
    {"chemical",     "/ˈkem.ɪ.kəl/",     "adj./n.", "化学的；化学物质",               "A chemical bond shares electrons."},
    {"chemistry",    "/ˈkem.ə.stri/",    "n.",      "化学",                           "Chemistry explains matter reactions."},
    {"chief",        "/tʃiːf/",          "adj./n.", "主要的；首席的；首领",           "The chief reason is energy loss."},
    {"child",        "/tʃaɪld/",         "n.",      "儿童；孩子",                     "Every child loves discovery."},
    {"choice",       "/tʃɔɪs/",          "n.",      "选择；选项",                     "Eliminate wrong multiple choices."},
    {"choose",       "/tʃuːz/",          "v.",      "选择；挑选",                     "Choose the simplest valid method."},
    {"circle",       "/ˈsɜːr.kəl/",      "n./v.",   "圆；圆圈；圈出",                 "Circumference of a circle is 2*pi*r."},
    {"circuit",      "/ˈsɜːr.kɪt/",      "n.",      "电路；回路",                     "Ohm's law governs simple circuits."},
    {"cite",         "/saɪt/",           "v.",      "引用；举例",                     "Always cite original evidence."},
    {"citizen",      "/ˈsɪt.ə.zən/",     "n.",      "公民；市民",                     "Every citizen shares responsibility."},
    {"city",         "/ˈsɪt.i/",         "n.",      "城市",                           "Modern cities rely on clean grids."},
    {"claim",        "/kleɪm/",          "v./n.",   "声称；主张；要求",               "Evaluate each claim objectively."},
    {"class",        "/klæs/",           "n.",      "班级；课；类别",                 "Take clear notes in class."},
    {"classic",      "/ˈklæs.ɪk/",       "adj./n.", "经典的；经典著作",               "This is a classic geometry proof."},
    {"classify",     "/ˈklæs.ə.faɪ/",    "v.",      "分类；归类",                     "Classify strokes as text or figure."},
    {"clean",        "/kliːn/",          "adj./v.", "干净的；清洁；清除",             "Keep your code clean and modular."},
    {"clear",        "/klɪr/",           "adj./v.", "清楚的；清晰的；清除",           "Write clear, readable steps."},
    {"climate",      "/ˈklaɪ.mət/",      "n.",      "气候；风气",                     "Climate patterns shift over decades."},
    {"clock",        "/klɑːk/",          "n.",      "时钟；计时器",                   "The focus clock tracks study time."},
    {"close",        "/kloʊz/",          "v./adj.", "关闭；接近的；密切的",           "Close unused files to save RAM."},
    {"cloud",        "/klaʊd/",          "n.",      "云；云端",                       "Cloud AI complements local NPU."},
    {"clue",         "/kluː/",           "n.",      "线索；提示",                     "Context gives clues to meaning."},
    {"code",         "/koʊd/",           "n./v.",   "代码；密码；编码",               "Clean C code runs fast on ARM."},
    {"coefficient",  "/ˌkoʊ.əˈfɪʃ.ənt/", "n.",      "系数",                           "Match the coefficient of x squared."},
    {"cold",         "/koʊld/",          "adj./n.", "冷的；寒冷；感冒",               "Cold air sinks below warm air."},
    {"collect",      "/kəˈlekt/",        "v.",      "收集；采集",                     "Collect mistakes for later review."},
    {"college",      "/ˈkɑː.lɪdʒ/",      "n.",      "大学；学院",                     "Prepare early for college courses."},
    {"color",        "/ˈkʌl.ər/",        "n./v.",   "颜色；着色",                     "RGB565 encodes 65536 colors."},
    {"column",       "/ˈkɑː.ləm/",       "n.",      "列；柱；专栏",                   "Sum each column of the table."},
    {"combine",      "/kəmˈbaɪn/",       "v.",      "结合；合并；化合",               "Combine like terms first."},
    {"come",         "/kʌm/",            "v.",      "来；到达；成为",                 "Good results come from consistency."},
    {"command",      "/kəˈmænd/",        "n./v.",   "命令；指令；掌握",               "Have a solid command of grammar."},
    {"comment",      "/ˈkɑː.ment/",      "n./v.",   "评论；注释",                     "Add brief comments to tricky logic."},
    {"common",       "/ˈkɑː.mən/",       "adj.",    "常见的；共同的；公约的",         "Find the greatest common divisor."},
    {"communicate",  "/kəˈmjuː.nə.keɪt/","v.",      "交流；沟通；传达",               "Clear writing communicates ideas."},
    {"community",    "/kəˈmjuː.nə.ti/",  "n.",      "社区；群落；共同体",             "Open-source communities share tools."},
    {"compare",      "/kəmˈper/",        "v.",      "比较；对比",                     "Compare the two methods carefully."},
    {"compete",      "/kəmˈpiːt/",       "v.",      "竞争；比赛",                     "Compete with your yesterday self."},
    {"complete",     "/kəmˈpliːt/",      "adj./v.", "完整的；完成",                   "Complete all steps before checking."},
    {"complex",      "/kəmˈpleks/",      "adj./n.", "复杂的；复数",                   "Simplify complex fractions first."},
    {"component",    "/kəmˈpoʊ.nənt/",   "n.",      "组件；成分；分量",               "Resolve a vector into components."},
    {"compose",      "/kəmˈpoʊz/",       "v.",      "组成；合成；创作",               "Compose text and figures smoothly."},
    {"compound",     "/ˈkɑːm.paʊnd/",    "n./adj.", "化合物；复合的",                 "Salt is an ionic compound."},
    {"compress",     "/kəmˈpres/",       "v.",      "压缩；压紧",                     "Deflate compresses PNG images."},
    {"compute",      "/kəmˈpjuːt/",      "v.",      "计算；推算",                     "Compute the exact integral."},
    {"computer",     "/kəmˈpjuː.tər/",   "n.",      "计算机；电脑",                   "Embedded computers power devices."},
    {"concentrate",  "/ˈkɑːn.sən.treɪt/","v.",      "集中（注意力）；浓缩",           "Concentrate for 25 minutes straight."},
    {"concept",      "/ˈkɑːn.sept/",     "n.",      "概念；观念",                     "Grasp the core concept deeply."},
    {"concern",      "/kənˈsɜːrn/",      "n./v.",   "关心；担忧；涉及",               "Memory usage is a key concern."},
    {"conclude",     "/kənˈkluːd/",      "v.",      "得出结论；结束",                 "Therefore, we conclude x = 3."},
    {"conclusion",   "/kənˈkluː.ʒən/",   "n.",      "结论；结尾",                     "Check if the conclusion follows."},
    {"condition",    "/kənˈdɪʃ.ən/",     "n.",      "条件；状况；环境",               "Verify the initial condition."},
    {"conduct",      "/kənˈdʌkt/",       "v./n.",   "进行；传导；行为",               "Metals conduct heat and electricity."},
    {"confident",    "/ˈkɑːn.fə.dənt/",  "adj.",    "自信的；确信的",                 "Preparation makes you confident."},
    {"confirm",      "/kənˈfɜːrm/",      "v.",      "确认；证实",                     "Confirm the settings before exit."},
    {"conflict",     "/ˈkɑːn.flɪkt/",    "n./v.",   "冲突；矛盾",                     "Resolve gesture conflicts cleanly."},
    {"confuse",      "/kənˈfjuːz/",      "v.",      "使困惑；混淆",                   "Don't confuse sine with cosine."},
    {"connect",      "/kəˈnekt/",        "v.",      "连接；联系",                     "Connect Wi-Fi to sync system time."},
    {"consequence",  "/ˈkɑːn.sə.kwəns/", "n.",      "后果；结果；推论",               "Every action has a consequence."},
    {"conserve",     "/kənˈsɜːrv/",      "v.",      "守恒；保存；节约",               "Energy is conserved in isolation."},
    {"consider",     "/kənˈsɪd.ər/",     "v.",      "考虑；认为",                     "Consider the negative root too."},
    {"consist",      "/kənˈsɪst/",       "v.",      "由……组成；在于",                 "An OS consists of kernel and shell."},
    {"consistent",   "/kənˈsɪs.tənt/",   "adj.",    "一致的；连贯的；坚持的",         "Consistent practice beats cramming."},
    {"constant",     "/ˈkɑːn.stənt/",    "n./adj.", "常数；常量；恒定的",             "The speed of light is a constant."},
    {"construct",    "/kənˈstrʌkt/",     "v.",      "构造；建造",                     "Construct a perpendicular line."},
    {"consume",      "/kənˈsuːm/",       "v.",      "消耗；消费",                     "Sleep mode consumes minimal power."},
    {"contact",      "/ˈkɑːn.tækt/",     "n./v.",   "接触；联系",                     "Maintain smooth pen contact."},
    {"contain",      "/kənˈteɪn/",       "v.",      "包含；容纳；控制",               "The bundle contains text and PNG."},
    {"content",      "/ˈkɑːn.tent/",     "n./adj.", "内容；含量；满足的",             "Focus on quality content."},
    {"context",      "/ˈkɑːn.tekst/",    "n.",      "上下文；语境；背景",             "Guess meanings from context."},
    {"continue",     "/kənˈtɪn.juː/",    "v.",      "继续；延续",                     "Continue scanning within 10s."},
    {"continuous",   "/kənˈtɪn.ju.əs/",  "adj.",    "连续的；持续的",                 "A continuous curve has no breaks."},
    {"contract",     "/ˈkɑːn.trækt/",    "n./v.",   "合同；收缩",                     "Most solids contract when cooled."},
    {"contrast",     "/ˈkɑːn.træst/",    "n./v.",   "对比；反差；对照",               "High contrast improves OCR."},
    {"contribute",   "/kənˈtrɪb.juːt/",  "v.",      "贡献；促成；投稿",               "Every detail contributes to quality."},
    {"control",      "/kənˈtroʊl/",      "n./v.",   "控制；控制变量；管理",           "Keep control variables fixed."},
    {"convenient",   "/kənˈviːn.jənt/",  "adj.",    "方便的；便利的",                 "A pocket pen is convenient to carry."},
    {"convert",      "/kənˈvɜːrt/",      "v.",      "转换；换算",                     "Convert degrees into radians."},
    {"coordinate",   "/koʊˈɔːr.də.nət/", "n./v.",   "坐标；协调",                     "Plot point (x, y) in coordinates."},
    {"copy",         "/ˈkɑː.pi/",        "n./v.",   "复制；副本",                     "Save a backup copy first."},
    {"core",         "/kɔːr/",           "n.",      "核心；果核",                     "Master the core theorems first."},
    {"corner",       "/ˈkɔːr.nər/",      "n.",      "角落；拐角",                     "Rounded corners soften the UI."},
    {"correct",      "/kəˈrekt/",        "adj./v.", "正确的；纠正；批改",             "Verify the correct answer."},
    {"correspond",   "/ˌkɔːr.əˈspɑːnd/", "v.",      "对应；相符；通信",               "Corresponding angles are equal."},
    {"cost",         "/kɔːst/",          "n./v.",   "成本；代价；花费",               "Optimize time and memory cost."},
    {"could",        "/kʊd/",            "v.",      "能够；可以（can 过去式）",       "Could you explain step two?"},
    {"count",        "/kaʊnt/",          "v./n.",   "计数；数数；重要",               "Every minute of focus counts."},
    {"country",      "/ˈkʌn.tri/",       "n.",      "国家；乡村",                     "Learn geography of every country."},
    {"couple",       "/ˈkʌp.əl/",        "n./v.",   "一对；几个；耦合",               "Read a couple of pages daily."},
    {"course",       "/kɔːrs/",          "n.",      "课程；过程；路线",               "Of course, practice helps."},
    {"cover",        "/ˈkʌv.ər/",        "v./n.",   "覆盖；涵盖；封面",               "Cover the answer to test yourself."},
    {"create",       "/kriˈeɪt/",        "v.",      "创造；创建",                     "Create a new study note."},
    {"credit",       "/ˈkred.ɪt/",       "n./v.",   "学分；信用；赞扬",               "Earn full credit on proofs."},
    {"crisis",       "/ˈkraɪ.sɪs/",      "n.",      "危机；关键时刻",                 "History studies economic crises."},
    {"critical",     "/ˈkrɪt.ɪ.kəl/",    "adj.",    "关键的；批判性的；临界的",       "Find the critical points of f(x)."},
    {"cross",        "/krɔːs/",          "v./n.",   "交叉；穿过；叉号",               "Two lines cross at one point."},
    {"culture",      "/ˈkʌl.tʃər/",      "n.",      "文化；培养",                     "Language reflects deep culture."},
    {"curious",      "/ˈkjʊr.i.əs/",     "adj.",    "好奇的；求知欲强的",             "Stay curious about how things work."},
    {"current",      "/ˈkɜːr.ənt/",      "adj./n.", "当前的；电流；水流",             "Electric current is measured in amps."},
    {"curve",        "/kɜːrv/",          "n./v.",   "曲线；弯曲",                     "The curve approaches the asymptote."},
    {"custom",       "/ˈkʌs.təm/",       "n./adj.", "自定义；习俗",                   "Load a custom vocabulary list."},
    {"cut",          "/kʌt/",            "v./n.",   "切；剪；削减",                   "Filter out half-cut edge rows."},
    {"cycle",        "/ˈsaɪ.kəl/",       "n./v.",   "周期；循环；骑行",               "One Pomodoro cycle lasts 25 minutes."},
    {"daily",        "/ˈdeɪ.li/",        "adj./adv.","每日的；日常的",                "Keep a daily vocabulary habit."},
    {"damage",       "/ˈdæm.ɪdʒ/",       "n./v.",   "损害；破坏",                     "Never write to read-only partitions."},
    {"danger",       "/ˈdeɪn.dʒər/",     "n.",      "危险；风险",                     "Warn users of low voltage danger."},
    {"dark",         "/dɑːrk/",          "adj./n.", "黑暗的；深色的",                 "Dark mode protects eyes at night."},
    {"data",         "/ˈdeɪ.tə/",        "n.",      "数据；资料",                     "Store user data in /userdisk."},
    {"date",         "/deɪt/",           "n./v.",   "日期；年代；约会",               "Sync date and time via NTP."},
    {"day",          "/deɪ/",            "n.",      "天；白天；时代",                 "Review flashcards every day."},
    {"deal",         "/diːl/",           "v./n.",   "处理；交易；大量",               "Deal with exceptions gracefully."},
    {"debate",       "/dɪˈbeɪt/",        "n./v.",   "辩论；讨论",                     "Debate sharpens logical thinking."},
    {"decade",       "/ˈdek.eɪd/",       "n.",      "十年",                           "Chips shrank vastly over a decade."},
    {"decay",        "/dɪˈkeɪ/",         "v./n.",   "衰变；衰减；腐烂",               "Exponential decay models half-life."},
    {"decide",       "/dɪˈsaɪd/",        "v.",      "决定；判断",                     "Decide which formula applies."},
    {"decimal",      "/ˈdes.ə.məl/",     "n./adj.", "小数；十进制的",                 "Round to two decimal places."},
    {"decision",     "/dɪˈsɪʒ.ən/",      "n.",      "决定；决策",                     "Make data-driven decisions."},
    {"declare",      "/dɪˈkler/",        "v.",      "声明；宣布",                     "Declare functions in headers."},
    {"decline",      "/dɪˈklaɪn/",       "v./n.",   "下降；婉拒；衰退",               "Error rates declined sharply."},
    {"decrease",     "/dɪˈkriːs/",       "v./n.",   "减少；降低",                     "Pressure decreases with altitude."},
    {"deduce",       "/dɪˈduːs/",        "v.",      "推导；演绎",                     "Deduce the theorem from axioms."},
    {"deep",         "/diːp/",           "adj.",    "深的；深刻的",                   "Deep understanding beats rote memory."},
    {"default",      "/dɪˈfɔːlt/",       "n./v.",   "默认值；默认",                   "Restore factory default settings."},
    {"defend",       "/dɪˈfend/",        "v.",      "保卫；辩护",                     "Defend your proof with rigor."},
    {"define",       "/dɪˈfaɪn/",        "v.",      "定义；限定",                     "Define every variable clearly."},
    {"definite",     "/ˈdef.ə.nət/",     "adj.",    "明确的；确定的；定（积分）",     "Evaluate the definite integral."},
    {"definition",   "/ˌdef.əˈnɪʃ.ən/",  "n.",      "定义；清晰度",                   "Start from the formal definition."},
    {"degree",       "/dɪˈɡriː/",        "n.",      "度；度数；程度；学位",           "Switch between degree and radian."},
    {"delay",        "/dɪˈleɪ/",         "n./v.",   "延迟；推迟",                     "Keep UI latency and delay tiny."},
    {"delete",       "/dɪˈliːt/",        "v.",      "删除；清除",                     "Delete unwanted draft notes."},
    {"deliver",      "/dɪˈlɪv.ər/",      "v.",      "递送；发表；交付",               "Deliver clean, tested code."},
    {"demand",       "/dɪˈmænd/",        "n./v.",   "需求；要求",                     "Supply and demand set prices."},
    {"demonstrate",  "/ˈdem.ən.streɪt/", "v.",      "证明；演示；展示",               "Demonstrate the law experimentally."},
    {"dense",        "/dens/",           "adj.",    "密集的；稠密的",                 "Dense text benefits from ten-line OCR."},
    {"density",      "/ˈden.sə.ti/",     "n.",      "密度",                           "Density equals mass divided by volume."},
    {"depend",       "/dɪˈpend/",        "v.",      "依赖；取决于",                   "Kinetic energy depends on velocity."},
    {"derive",       "/dɪˈraɪv/",        "v.",      "推导；源自；求导",               "Derive the quadratic formula."},
    {"describe",     "/dɪˈskraɪb/",      "v.",      "描述；形容",                     "Describe the motion qualitatively."},
    {"design",       "/dɪˈzaɪn/",        "n./v.",   "设计；方案",                     "Design cleanly for 640x172 screens."},
    {"desire",       "/dɪˈzaɪər/",       "n./v.",   "渴望；愿望",                     "Curiosity fuels the desire to learn."},
    {"detail",       "/ˈdiː.teɪl/",      "n.",      "细节；详情",                     "Check every detail of the proof."},
    {"detect",       "/dɪˈtekt/",        "v.",      "检测；发现；探测",               "Detect text rows automatically."},
    {"determine",    "/dɪˈtɜːr.mɪn/",    "v.",      "决定；确定；测定",               "Two points determine a straight line."},
    {"develop",      "/dɪˈvel.əp/",      "v.",      "发展；开发；培养",               "Develop strong analytical habits."},
    {"device",       "/dɪˈvaɪs/",        "n.",      "设备；装置",                     "The dictionary pen is a Linux device."},
    {"diagram",      "/ˈdaɪ.ə.ɡræm/",    "n.",      "图表；示意图；配图",             "Scan the geometry diagram too."},
    {"diameter",     "/daɪˈæm.ə.tər/",   "n.",      "直径",                           "Diameter is twice the radius."},
    {"dictionary",   "/ˈdɪk.ʃə.ner.i/",  "n.",      "词典；字典",                     "Instant offline dictionary lookup."},
    {"differ",       "/ˈdɪf.ər/",        "v.",      "不同；有差异",                   "Isotopes differ in neutron count."},
    {"difference",   "/ˈdɪf.ər.əns/",    "n.",      "差异；差值",                     "Find the difference between a and b."},
    {"different",    "/ˈdɪf.ər.ənt/",    "adj.",    "不同的；各种的",                 "Try two different approaches."},
    {"difficult",    "/ˈdɪf.ə.kəlt/",    "adj.",    "困难的；艰难的",                 "Save difficult problems to notes."},
    {"digit",        "/ˈdɪdʒ.ɪt/",       "n.",      "数字；数位",                     "Significant digits show precision."},
    {"digital",      "/ˈdɪdʒ.ə.təl/",    "adj.",    "数字的；数码的",                 "Digital notes are easy to search."},
    {"dimension",    "/dɪˈmen.ʃən/",     "n.",      "维度；尺寸；量纲",               "Check physical dimensions first."},
    {"direct",       "/dəˈrekt/",        "adj./v.", "直接的；指导",                   "Direct proportion passes through (0,0)."},
    {"direction",    "/dəˈrek.ʃən/",     "n.",      "方向；指导；说明",               "A vector has magnitude and direction."},
    {"discover",     "/dɪˈskʌv.ər/",     "v.",      "发现；发掘",                     "Newton discovered universal gravity."},
    {"discuss",      "/dɪˈskʌs/",        "v.",      "讨论；论述",                     "Discuss tricky ideas with peers."},
    {"disease",      "/dɪˈziːz/",        "n.",      "疾病",                           "Vaccines prevent infectious diseases."},
    {"display",      "/dɪˈspleɪ/",       "v./n.",   "显示；展示；显示屏",             "The display runs at 640x172 RGB565."},
    {"distance",     "/ˈdɪs.təns/",      "n.",      "距离；间距",                     "Distance equals speed times time."},
    {"distinct",     "/dɪˈstɪŋkt/",      "adj.",    "明显的；截然不同的",             "The equation has two distinct roots."},
    {"distribute",   "/dɪˈstrɪb.juːt/",  "v.",      "分配；分布",                     "Apply the distributive law."},
    {"divide",       "/dɪˈvaɪd/",        "v.",      "除；划分；分开",                 "Never divide by zero."},
    {"do",           "/duː/",            "v.",      "做；干；助动词",                 "Do your best every single day."},
    {"document",     "/ˈdɑːk.jə.mənt/",  "n./v.",   "文档；文件；记录",               "Document every public API clearly."},
    {"domain",       "/doʊˈmeɪn/",       "n.",      "定义域；领域；域名",             "Check the domain of log(x)."},
    {"double",       "/ˈdʌb.əl/",        "adj./v.", "双倍的；加倍",                   "Double-check signs before answering."},
    {"doubt",        "/daʊt/",           "n./v.",   "怀疑；疑问",                     "When in doubt, verify with a test."},
    {"down",         "/daʊn/",           "adv./prep.","向下；沿着",                   "Swipe down for quick settings."},
    {"draft",        "/dræft/",          "n./v.",   "草稿；起草",                     "Revise your first essay draft."},
    {"draw",         "/drɔː/",           "v.",      "画；绘制；得出（结论）",         "Draw a free-body diagram first."},
    {"dream",        "/driːm/",          "n./v.",   "梦想；做梦",                     "Turn big dreams into daily plans."},
    {"drive",        "/draɪv/",          "v./n.",   "驱动；驾驶；动力",               "Curiosity drives scientific progress."},
    {"drop",         "/drɑːp/",          "v./n.",   "下降；滴落；丢弃",               "Voltage drops across a resistor."},
    {"due",          "/duː/",            "adj.",    "到期的；应得的；由于",           "Due to friction, speed decreases."},
    {"during",       "/ˈdʊr.ɪŋ/",        "prep.",   "在……期间",                       "Stay silent during the test."},
    {"duty",         "/ˈduː.ti/",        "n.",      "责任；义务；职责",               "Do your duty responsibly."},
    {"dynamic",      "/daɪˈnæm.ɪk/",     "adj.",    "动态的；动力的",                 "Dynamic equilibrium keeps rates equal."},
    {"each",         "/iːtʃ/",           "det.",    "每个；各自",                     "Check each term independently."},
    {"early",        "/ˈɜːr.li/",        "adj./adv.","早的；早期的",                  "Start reviewing early."},
    {"earn",         "/ɜːrn/",           "v.",      "赚得；赢得",                     "Earn respect through hard work."},
    {"earth",        "/ɜːrθ/",           "n.",      "地球；土地",                     "Earth rotates once every 24 hours."},
    {"east",         "/iːst/",           "n./adj.", "东方；东部的",                   "The sun rises in the east."},
    {"easy",         "/ˈiː.zi/",         "adj.",    "容易的；轻松的",                 "Good abstractions make tasks easy."},
    {"eat",          "/iːt/",            "v.",      "吃；进食",                       "Eat a balanced breakfast."},
    {"echo",         "/ˈek.oʊ/",         "n./v.",   "回声；回响",                     "Sonar measures depth using echoes."},
    {"economy",      "/ɪˈkɑː.nə.mi/",    "n.",      "经济；节约",                     "Global economy links nations."},
    {"edge",         "/edʒ/",            "n.",      "边缘；棱；优势",                 "A cube has twelve edges."},
    {"edit",         "/ˈed.ɪt/",         "v.",      "编辑；修改",                     "Edit your notes anytime."},
    {"educate",      "/ˈedʒ.ə.keɪt/",    "v.",      "教育；培养",                     "Schools educate future thinkers."},
    {"education",    "/ˌedʒ.əˈkeɪ.ʃən/", "n.",      "教育；培养",                     "Education opens countless doors."},
    {"effect",       "/ɪˈfekt/",         "n.",      "效果；影响；效应",               "Study the photoelectric effect."},
    {"effective",    "/ɪˈfek.tɪv/",      "adj.",    "有效的；高效的",                 "Active recall is highly effective."},
    {"efficient",    "/ɪˈfɪʃ.ənt/",      "adj.",    "高效能的；节省资源的",           "Write memory-efficient C code."},
    {"effort",       "/ˈef.ərt/",        "n.",      "努力；尝试",                     "Consistent effort yields mastery."},
    {"either",       "/ˈiː.ðər/",        "det./conj.","两者之一；也（不）",           "Either method gives the same answer."},
    {"electric",     "/ɪˈlek.trɪk/",     "adj.",    "电的；电动的",                   "Electric fields exert force on charge."},
    {"electron",     "/ɪˈlek.trɑːn/",    "n.",      "电子",                           "Electrons orbit atomic nuclei."},
    {"element",      "/ˈel.ə.mənt/",     "n.",      "元素；要素；元件",               "Hydrogen is the lightest element."},
    {"eliminate",    "/ɪˈlɪm.ə.neɪt/",   "v.",      "消除；消元；淘汰",               "Eliminate y from the two equations."},
    {"else",         "/els/",            "adv.",    "其他；另外",                     "Check if anything else is missing."},
    {"emerge",       "/ɪˈmɜːrdʒ/",       "v.",      "浮现；出现",                     "Patterns emerge from large datasets."},
    {"emotion",      "/ɪˈmoʊ.ʃən/",      "n.",      "情感；情绪",                     "Poetry expresses deep emotion."},
    {"emphasis",     "/ˈem.fə.sɪs/",     "n.",      "强调；重点",                     "Place emphasis on understanding."},
    {"employ",       "/ɪmˈplɔɪ/",        "v.",      "雇用；使用；采用",               "Employ binary search for speed."},
    {"empty",        "/ˈemp.ti/",        "adj./v.", "空的；清空",                     "The empty set has zero elements."},
    {"enable",       "/ɪnˈeɪ.bəl/",      "v.",      "启用；使能够",                   "Enable ten-line mode for paragraphs."},
    {"encourage",    "/ɪnˈkɜːr.ɪdʒ/",    "v.",      "鼓励；促进",                     "Teachers encourage curiosity."},
    {"end",          "/end/",            "n./v.",   "结束；末端",                     "Verify units at the end."},
    {"energy",       "/ˈen.ər.dʒi/",     "n.",      "能量；精力；能源",               "Energy changes form but never vanishes."},
    {"engage",       "/ɪnˈɡeɪdʒ/",       "v.",      "参与；吸引；从事",               "Engage actively with each problem."},
    {"engine",       "/ˈen.dʒɪn/",       "n.",      "引擎；发动机",                   "The NPU OCR engine runs offline."},
    {"enhance",      "/ɪnˈhæns/",        "v.",      "增强；提高",                     "Contrast normalization enhances OCR."},
    {"enjoy",        "/ɪnˈdʒɔɪ/",        "v.",      "享受；喜爱",                     "Enjoy the joy of problem solving."},
    {"enough",       "/ɪˈnʌf/",          "det./adv.","足够的；充分地",                "Sleep enough before exam day."},
    {"ensure",       "/ɪnˈʃʊr/",         "v.",      "确保；保证",                     "Unit tests ensure reliability."},
    {"enter",        "/ˈen.tər/",        "v.",      "进入；输入",                     "Enter an expression to evaluate."},
    {"entire",       "/ɪnˈtaɪər/",       "adj.",    "整个的；全部的",                 "Scan the entire question smoothly."},
    {"entry",        "/ˈen.tri/",        "n.",      "词条；入口；条目",               "Save this entry to your wordbook."},
    {"environment",  "/ɪnˈvaɪ.rən.mənt/","n.",      "环境；生态环境",                 "Protect our natural environment."},
    {"equal",        "/ˈiː.kwəl/",       "adj./v.", "等于；相等的",                   "Two plus two equals four."},
    {"equation",     "/ɪˈkweɪ.ʒən/",     "n.",      "方程；等式",                     "Solve the quadratic equation for x."},
    {"equilibrium",  "/ˌiː.kwəˈlɪb.ri.əm/","n.",    "平衡；均衡",                     "Forces sum to zero in equilibrium."},
    {"equip",        "/ɪˈkwɪp/",         "v.",      "装备；配备",                     "The pen is equipped with an NPU."},
    {"equivalent",   "/ɪˈkwɪv.ə.lənt/",  "adj./n.", "等价的；相等的",                 "These two fractions are equivalent."},
    {"error",        "/ˈer.ər/",         "n.",      "错误；误差",                     "Learn deeply from every error."},
    {"escape",       "/ɪˈskeɪp/",        "v./n.",   "逃脱；逸出；转义",               "Escape quotes inside JSON strings."},
    {"especially",   "/ɪˈspeʃ.əl.i/",    "adv.",    "尤其；特别",                     "Review formulas, especially trig."},
    {"essay",        "/ˈes.eɪ/",         "n.",      "散文；短文；作文",               "Outline your essay before writing."},
    {"essential",    "/ɪˈsen.ʃəl/",      "adj.",    "必不可少的；本质的",             "Vocabulary is essential for reading."},
    {"establish",    "/ɪˈstæb.lɪʃ/",     "v.",      "建立；确立；证实",               "Establish a steady study routine."},
    {"estimate",     "/ˈes.tə.meɪt/",    "v./n.",   "估计；估算",                     "Estimate the answer to spot bugs."},
    {"evaluate",     "/ɪˈvæl.ju.eɪt/",   "v.",      "求值；评估；评价",               "Evaluate sin(30) in degree mode."},
    {"even",         "/ˈiː.vən/",        "adv./adj.","甚至；偶数的；平的",            "Every even integer divides by 2."},
    {"event",        "/ɪˈvent/",         "n.",      "事件；活动",                     "Touch events wake the screen."},
    {"ever",         "/ˈev.ər/",         "adv.",    "曾经；永远",                     "Keep improving more than ever."},
    {"every",        "/ˈev.ri/",         "det.",    "每一个；所有的",                 "Every detail matters in systems."},
    {"evidence",     "/ˈev.ə.dəns/",     "n.",      "证据；依据",                     "Support hypotheses with evidence."},
    {"evident",      "/ˈev.ə.dənt/",     "adj.",    "明显的；显然的",                 "The trend is evident from the plot."},
    {"evolve",       "/ɪˈvɑːlv/",        "v.",      "进化；演变；发展",               "Species evolve via natural selection."},
    {"exact",        "/ɪɡˈzækt/",        "adj.",    "精确的；确切的",                 "Keep exact fractions when possible."},
    {"exam",         "/ɪɡˈzæm/",         "n.",      "考试；测验",                     "Review your mistake book before exams."},
    {"examine",      "/ɪɡˈzæm.ɪn/",      "v.",      "检查；审视；考察",               "Examine both cases carefully."},
    {"example",      "/ɪɡˈzæm.pəl/",     "n.",      "例子；范例",                     "Work through a concrete example."},
    {"exceed",       "/ɪkˈsiːd/",        "v.",      "超过；超出",                     "RAM must not exceed 90 MiB."},
    {"excellent",    "/ˈek.səl.ənt/",    "adj.",    "优秀的；极好的",                 "An excellent proof is concise."},
    {"except",       "/ɪkˈsept/",        "prep.",   "除……之外",                       "All primes are odd except 2."},
    {"exchange",     "/ɪksˈtʃeɪndʒ/",    "n./v.",   "交换；交流",                     "Swap values during sorting."},
    {"exclude",      "/ɪkˈskluːd/",      "v.",      "排除；不包括",                   "Exclude zero from the denominator."},
    {"exercise",     "/ˈek.sər.saɪz/",   "n./v.",   "练习；锻炼",                     "Do ten practice exercises daily."},
    {"exist",        "/ɪɡˈzɪst/",        "v.",      "存在；生存",                     "A unique solution exists."},
    {"exit",         "/ˈek.sɪt/",        "v./n.",   "退出；出口",                     "Swipe left edge to exit cleanly."},
    {"expand",       "/ɪkˈspænd/",       "v.",      "展开；扩大；膨胀",               "Expand (a + b)^2 into three terms."},
    {"expect",       "/ɪkˈspekt/",       "v.",      "预期；期望",                     "Compare actual vs expected output."},
    {"experience",   "/ɪkˈspɪr.i.əns/",  "n./v.",   "经验；经历；体验",               "Learn from hands-on experience."},
    {"experiment",   "/ɪkˈsper.ə.mənt/", "n./v.",   "实验；试验",                     "Repeat the experiment to verify."},
    {"expert",       "/ˈek.spɜːrt/",     "n./adj.", "专家；熟练的",                   "Practice turns novices into experts."},
    {"explain",      "/ɪkˈspleɪn/",      "v.",      "解释；说明",                     "Explain the theorem in plain words."},
    {"explicit",     "/ɪkˈsplɪs.ɪt/",    "adj.",    "明确的；显式的",                 "Write an explicit formula for a_n."},
    {"explore",      "/ɪkˈsplɔːr/",      "v.",      "探索；探究",                     "Explore files in /userdisk."},
    {"exponent",     "/ɪkˈspoʊ.nənt/",   "n.",      "指数；幂",                       "Add exponents when multiplying powers."},
    {"export",       "/ɪkˈspɔːrt/",      "v./n.",   "导出；出口",                     "Export scan bundles as PNG + JSON."},
    {"express",      "/ɪkˈspres/",       "v./adj.", "表达；表示；快速的",             "Express y in terms of x."},
    {"expression",   "/ɪkˈspreʃ.ən/",    "n.",      "表达式；表达；表情",             "Simplify the algebraic expression."},
    {"extend",       "/ɪkˈstend/",       "v.",      "延长；扩展；延伸",               "Extend line AB to meet CD."},
    {"external",     "/ɪkˈstɜːr.nəl/",   "adj.",    "外部的；外接的",                 "No external force acts on the system."},
    {"extra",        "/ˈek.strə/",       "adj.",    "额外的；附加的",                 "Take an extra scan for the figure."},
    {"extract",      "/ɪkˈstrækt/",      "v./n.",   "提取；萃取；摘录",               "Extract key facts from the passage."},
    {"extreme",      "/ɪkˈstriːm/",      "adj./n.", "极端的；极值",                   "Test extreme boundary inputs."},
    {"eye",          "/aɪ/",             "n.",      "眼睛；目光",                     "Protect your eyes with good lighting."},
    {"face",         "/feɪs/",           "n./v.",   "面；脸；面对",                   "A cube has six square faces."},
    {"fact",         "/fækt/",           "n.",      "事实；真相",                     "Base conclusions on verified facts."},
    {"factor",       "/ˈfæk.tər/",       "n./v.",   "因数；因素；因式分解",           "Factor x^2 - 9 into (x-3)(x+3)."},
    {"fail",         "/feɪl/",           "v.",      "失败；未通过",                   "Never fear failing a first attempt."},
    {"fair",         "/fer/",            "adj./n.", "公平的；合理的；集市",           "Ensure a fair controlled test."},
    {"fall",         "/fɔːl/",           "v./n.",   "下落；下降；秋天",               "Free fall has acceleration g."},
    {"false",        "/fɔːls/",          "adj.",    "错误的；假的",                   "Return true on success, false on error."},
    {"familiar",     "/fəˈmɪl.jər/",     "adj.",    "熟悉的；常见的",                 "Become familiar with core idioms."},
    {"family",       "/ˈfæm.ə.li/",      "n.",      "家庭；族；科",                   "Noble gases form one element family."},
    {"famous",       "/ˈfeɪ.məs/",       "adj.",    "著名的；出名的",                 "Pythagoras proved a famous theorem."},
    {"far",          "/fɑːr/",           "adj./adv.","远的；远远地",                  "How far does the car travel in 5s?"},
    {"fast",         "/fæst/",           "adj./adv.","快的；迅速地",                  "Fast sweeping still stitches cleanly."},
    {"feature",      "/ˈfiː.tʃər/",      "n./v.",   "特征；功能；特性",               "Each app focuses on clear features."},
    {"feel",         "/fiːl/",           "v.",      "感觉；觉得；触摸",               "Animations should feel responsive."},
    {"few",          "/fjuː/",           "det.",    "很少；几个",                     "Only a few lines of code are needed."},
    {"field",        "/fiːld/",          "n.",      "场；领域；字段；田野",           "A magnetic field surrounds currents."},
    {"figure",       "/ˈfɪɡ.jər/",       "n./v.",   "图形；配图；数字；算出",         "Align the figure below the question."},
    {"file",         "/faɪl/",           "n./v.",   "文件；档案",                     "Open text files in the reader app."},
    {"fill",         "/fɪl/",            "v.",      "填充；填满",                     "Fill in the blanks carefully."},
    {"filter",       "/ˈfɪl.tər/",       "n./v.",   "过滤；滤波器",                   "Filter notes by subject tag."},
    {"final",        "/ˈfaɪ.nəl/",       "adj.",    "最终的；期末的",                 "Check the final result once more."},
    {"find",         "/faɪnd/",          "v.",      "找到；求（解）；发现",           "Find the roots of f(x) = 0."},
    {"fine",         "/faɪn/",           "adj.",    "好的；精细的；晴朗的",           "Fine-tune contrast thresholds."},
    {"finish",       "/ˈfɪn.ɪʃ/",        "v./n.",   "完成；结束",                     "Tap Finish to save the scan."},
    {"finite",       "/ˈfaɪ.naɪt/",      "adj.",    "有限的",                         "Every real computer has finite RAM."},
    {"fire",         "/faɪər/",          "n./v.",   "火；触发；发射",                 "Combustion releases heat and fire."},
    {"first",        "/fɜːrst/",         "adj./adv.","第一的；首先",                  "Understand the problem first."},
    {"fit",          "/fɪt/",            "v./adj.", "适合；拟合；健康的",             "Fit a straight line to the points."},
    {"fix",          "/fɪks/",           "v./n.",   "修复；固定",                     "Fix bugs with regression tests."},
    {"flag",         "/flæɡ/",           "n.",      "标志；旗帜；选项",               "Pass --json flag for diagnostics."},
    {"flat",         "/flæt/",           "adj.",    "平的；平坦的",                   "Hold the pen flat on the page."},
    {"flow",         "/floʊ/",           "n./v.",   "流动；流程；流量",               "Keep the study workflow smooth."},
    {"fluid",        "/ˈfluː.ɪd/",       "n./adj.", "流体；流畅的",                   "Liquids and gases are both fluids."},
    {"focus",        "/ˈfoʊ.kəs/",       "n./v.",   "专注；焦点；聚焦",               "Start a 25-minute focus session."},
    {"follow",       "/ˈfɑː.loʊ/",       "v.",      "跟随；遵循；理解",               "Follow each derivation step."},
    {"font",         "/fɑːnt/",          "n.",      "字体",                           "FreeType renders crisp CJK fonts."},
    {"food",         "/fuːd/",           "n.",      "食物；营养",                     "Healthy food fuels concentration."},
    {"foot",         "/fʊt/",            "n.",      "脚；英尺；底部",                 "Drop a perpendicular foot to AB."},
    {"force",        "/fɔːrs/",          "n./v.",   "力；力量；迫使",                 "Force equals mass times acceleration."},
    {"foreign",      "/ˈfɔːr.ən/",       "adj.",    "外国的；外来的",                 "Learn foreign languages daily."},
    {"forget",       "/fərˈɡet/",        "v.",      "忘记；遗忘",                     "Spaced review fights forgetting."},
    {"form",         "/fɔːrm/",          "n./v.",   "形式；表格；形成",               "Write the answer in simplest form."},
    {"formal",       "/ˈfɔːr.məl/",      "adj.",    "正式的；规范的",                 "Use formal language in essays."},
    {"format",       "/ˈfɔːr.mæt/",      "n./v.",   "格式；格式化",                   "Switch between plain and LaTeX format."},
    {"formula",      "/ˈfɔːr.mjə.lə/",   "n.",      "公式；化学式；配方",             "Memorize and derive key formulas."},
    {"forward",      "/ˈfɔːr.wərd/",     "adv./adj.","向前；前进的",                  "Move forward one step at a time."},
    {"foundation",   "/faʊnˈdeɪ.ʃən/",   "n.",      "基础；地基",                     "Build a rock-solid math foundation."},
    {"fraction",     "/ˈfræk.ʃən/",      "n.",      "分数；一小部分",                 "Reduce the fraction to lowest terms."},
    {"frame",        "/freɪm/",          "n./v.",   "帧；框架；参照系",               "Grab 100 scanner frames per second."},
    {"free",         "/friː/",           "adj./v.", "自由的；免费的；空闲的；释放",   "Free allocated memory cleanly."},
    {"frequency",    "/ˈfriː.kwən.si/",  "n.",      "频率；次数",                     "Frequency is the inverse of period."},
    {"fresh",        "/freʃ/",           "adj.",    "新鲜的；清新的",                 "Return with a fresh perspective."},
    {"friction",     "/ˈfrɪk.ʃən/",      "n.",      "摩擦力；摩擦",                   "Friction opposes relative motion."},
    {"friend",       "/frend/",          "n.",      "朋友；伙伴",                     "Study together with a good friend."},
    {"front",        "/frʌnt/",          "n./adj.", "前面；正面的",                   "Show the question on card front."},
    {"full",         "/fʊl/",            "adj.",    "满的；完整的",                   "Tap preview for full-screen view."},
    {"function",     "/ˈfʌŋk.ʃən/",      "n./v.",   "函数；功能；起作用",             "A function maps each x to one y."},
    {"fundamental",  "/ˌfʌn.dəˈmen.təl/","adj.",    "基本的；根本的",                 "Fundamental theorem of calculus."},
    {"future",       "/ˈfjuː.tʃər/",     "n./adj.", "未来；将来的",                   "Today's effort shapes the future."},
    {"gain",         "/ɡeɪn/",           "v./n.",   "获得；增益；增加",               "Gain insight from tough questions."},
    {"gap",          "/ɡæp/",            "n.",      "间隔；缺口；差距",               "Fill knowledge gaps with notes."},
    {"gas",          "/ɡæs/",            "n.",      "气体；天然气",                   "Ideal gas follows PV = nRT."},
    {"gather",       "/ˈɡæð.ər/",        "v.",      "收集；聚集",                     "Gather all given data first."},
    {"general",      "/ˈdʒen.ər.əl/",    "adj./n.", "一般的；通用的；将军",           "Prove the general case for all n."},
    {"generate",     "/ˈdʒen.ə.reɪt/",   "v.",      "生成；产生",                     "Generate step-by-step explanations."},
    {"geometry",     "/dʒiˈɑː.mə.tri/",  "n.",      "几何学",                         "Draw clear diagrams in geometry."},
    {"get",          "/ɡet/",            "v.",      "得到；变得；理解",               "Did you get the main idea?"},
    {"give",         "/ɡɪv/",            "v.",      "给；提供；给出",                 "Give reasons for each step."},
    {"global",       "/ˈɡloʊ.bəl/",      "adj.",    "全局的；全球的",                 "Global back gesture works everywhere."},
    {"go",           "/ɡoʊ/",            "v.",      "去；走；进行",                   "Go over your notes before bed."},
    {"goal",         "/ɡoʊl/",           "n.",      "目标；目的",                     "Set a realistic daily study goal."},
    {"good",         "/ɡʊd/",            "adj.",    "好的；优秀的",                   "Good habits compound over time."},
    {"govern",       "/ˈɡʌv.ərn/",       "v.",      "支配；统治；控制",               "Simple laws govern complex motion."},
    {"grade",        "/ɡreɪd/",          "n./v.",   "成绩；年级；等级",               "Focus on mastery, not just grades."},
    {"gradual",      "/ˈɡrædʒ.u.əl/",    "adj.",    "逐渐的；渐进的",                 "Mastery is a gradual process."},
    {"grammar",      "/ˈɡræm.ər/",       "n.",      "语法",                           "Grammar organizes clear sentences."},
    {"graph",        "/ɡræf/",           "n./v.",   "图像；图表；画图",               "Sketch the graph of y = sin(x)."},
    {"gravity",      "/ˈɡræv.ə.ti/",     "n.",      "重力；引力",                     "Gravity keeps planets in orbit."},
    {"great",        "/ɡreɪt/",          "adj.",    "伟大的；极好的；大的",           "Take great care with minus signs."},
    {"green",        "/ɡriːn/",          "adj./n.", "绿色的；环保的",                 "Green badge means NPU is ready."},
    {"ground",       "/ɡraʊnd/",         "n.",      "地面；接地；理由",               "Check solid ground facts first."},
    {"group",        "/ɡruːp/",          "n./v.",   "组；群；分组",                   "Group cards by subject tag."},
    {"grow",         "/ɡroʊ/",           "v.",      "生长；增长；变得",               "Exponentials grow very rapidly."},
    {"guarantee",    "/ˌɡer.ənˈtiː/",    "v./n.",   "保证；担保",                     "Tests guarantee zero regressions."},
    {"guess",        "/ɡes/",            "v./n.",   "猜测；推测",                     "Verify rather than guess blindly."},
    {"guide",        "/ɡaɪd/",           "n./v.",   "指南；引导",                     "Let examples guide your thinking."},
    {"habit",        "/ˈhæb.ɪt/",        "n.",      "习惯",                           "Daily review is a winning habit."},
    {"half",         "/hæf/",            "n./adj.", "一半；半个",                     "Half of 640 pixels is 320."},
    {"hand",         "/hænd/",           "n./v.",   "手；递交；指针",                 "Supports left and right hand scan."},
    {"handle",       "/ˈhæn.dəl/",       "v./n.",   "处理；操作；手柄",               "Handle network timeouts gracefully."},
    {"happen",       "/ˈhæp.ən/",        "v.",      "发生；碰巧",                     "What happens as x approaches 0?"},
    {"happy",        "/ˈhæp.i/",         "adj.",    "快乐的；高兴的",                 "Feel happy after cracking a proof."},
    {"hard",         "/hɑːrd/",          "adj./adv.","困难的；硬的；努力地",          "Break hard problems into parts."},
    {"have",         "/hæv/",            "v.",      "有；拥有；必须",                 "Have patience with deep topics."},
    {"head",         "/hed/",            "n./v.",   "头；头部；负责人",               "Keep the scan head steady."},
    {"health",       "/helθ/",           "n.",      "健康；系统状态",                 "Run a7-doctor to check OS health."},
    {"hear",         "/hɪr/",            "v.",      "听见；听说",                     "Listen carefully to pronunciation."},
    {"heart",        "/hɑːrt/",          "n.",      "心脏；核心",                     "Logic is the heart of math."},
    {"heat",         "/hiːt/",           "n./v.",   "热量；加热",                     "Heat flows from hot to cold."},
    {"heavy",        "/ˈhev.i/",         "adj.",    "重的；繁重的",                   "Avoid heavy allocations in RAM."},
    {"height",       "/haɪt/",           "n.",      "高度；身高",                     "Screen height is 172 pixels."},
    {"help",         "/help/",           "v./n.",   "帮助；助手",                     "Ask AI for a hint, not just answers."},
    {"here",         "/hɪr/",            "adv.",    "这里；在这里",                   "Tap here to flip the flashcard."},
    {"hidden",       "/ˈhɪd.ən/",        "adj.",    "隐藏的",                         "Check hidden constraints in wordings."},
    {"high",         "/haɪ/",            "adj./adv.","高的；高度的",                  "High accuracy requires clean frames."},
    {"history",      "/ˈhɪs.tər.i/",     "n.",      "历史；历史记录",                 "Browse recent scan history."},
    {"hold",         "/hoʊld/",          "v./n.",   "握住；按住；成立",               "Hold Voice key to speak."},
    {"home",         "/hoʊm/",           "n./adv.", "主页；家",                       "Return to the Home launcher."},
    {"honest",       "/ˈɑː.nɪst/",       "adj.",    "诚实的；坦率的",                 "Be honest about what you know."},
    {"hope",         "/hoʊp/",           "n./v.",   "希望；期望",                     "Hope paired with action works."},
    {"horizontal",   "/ˌhɔːr.əˈzɑːn.təl/","adj.",   "水平的；横向的",                 "The screen uses horizontal layout."},
    {"hot",          "/hɑːt/",           "adj.",    "热的；热门的",                   "Monitor CPU temperature when hot."},
    {"hour",         "/aʊər/",           "n.",      "小时",                           "Study in focused one-hour blocks."},
    {"house",        "/haʊs/",           "n.",      "房屋；住宅",                     "A clean workspace keeps calm."},
    {"how",          "/haʊ/",            "adv.",    "如何；怎样；多少",               "Understand why and how it works."},
    {"however",      "/haʊˈev.ər/",      "adv.",    "然而；不过；无论如何",           "However, edge cases still matter."},
    {"huge",         "/hjuːdʒ/",         "adj.",    "巨大的；庞大的",                 "Huge images are resized first."},
    {"human",        "/ˈhjuː.mən/",      "adj./n.", "人类的；人",                     "Human curiosity drives science."},
    {"hydrogen",     "/ˈhaɪ.drə.dʒən/",  "n.",      "氢；氢气",                       "Hydrogen has atomic number 1."},
    {"hypothesis",   "/haɪˈpɑː.θə.sɪs/", "n.",      "假设；假说",                     "Test your hypothesis with data."},
    {"idea",         "/aɪˈdiː.ə/",       "n.",      "想法；主意；概念",               "Write down the main idea."},
    {"ideal",        "/aɪˈdiː.əl/",      "adj./n.", "理想的；理想",                   "An ideal wire has zero resistance."},
    {"identify",     "/aɪˈden.tə.faɪ/",  "v.",      "识别；鉴定；找出",               "Identify knowns and unknowns."},
    {"ignore",       "/ɪɡˈnɔːr/",        "v.",      "忽略；忽视",                     "Ignore air resistance in simple models."},
    {"image",        "/ˈɪm.ɪdʒ/",        "n.",      "图像；图片；形象",               "View the stitched scan image."},
    {"imagine",      "/ɪˈmædʒ.ɪn/",      "v.",      "想象；设想",                     "Imagine rotating the 3D shape."},
    {"immediate",    "/ɪˈmiː.di.ət/",    "adj.",    "立即的；直接的",                 "Immediate feedback speeds learning."},
    {"impact",       "/ˈɪm.pækt/",       "n./v.",   "影响；冲击",                     "Measure the impact of each change."},
    {"implement",    "/ˈɪm.plə.ment/",   "v./n.",   "实现；执行；工具",               "Implement the algorithm in pure C."},
    {"imply",        "/ɪmˈplaɪ/",        "v.",      "暗示；意味着；蕴含",             "A = B and B = C imply A = C."},
    {"import",       "/ɪmˈpɔːrt/",       "v./n.",   "导入；进口",                     "Import scanned questions into notes."},
    {"important",    "/ɪmˈpɔːr.tənt/",   "adj.",    "重要的；重大的",                 "Highlight important formulas."},
    {"impossible",   "/ɪmˈpɑː.sə.bəl/",  "adj.",    "不可能的",                       "Division by zero is impossible."},
    {"improve",      "/ɪmˈpruːv/",       "v.",      "提高；改进；改善",               "Improve accuracy step by step."},
    {"include",      "/ɪnˈkluːd/",       "v.",      "包括；包含",                     "Include the diagram when asking AI."},
    {"income",       "/ˈɪn.kʌm/",        "n.",      "收入；所得",                     "Budget tracks income and expenses."},
    {"increase",     "/ɪnˈkriːs/",       "v./n.",   "增加；增长",                     "Increase brightness outdoors."},
    {"indeed",       "/ɪnˈdiːd/",        "adv.",    "确实；实际上",                   "Indeed, the proof is complete."},
    {"independent",  "/ˌɪn.dɪˈpen.dənt/","adj.",    "独立的；自变量的",               "x is the independent variable."},
    {"index",        "/ˈɪn.deks/",       "n.",      "索引；指数；下标",               "Array index starts at zero."},
    {"indicate",     "/ˈɪn.də.keɪt/",    "v.",      "表明；指示；显示",               "A red icon indicates recording."},
    {"individual",   "/ˌɪn.dəˈvɪdʒ.u.əl/","adj./n.","个人的；个体的",                "Review each individual mistake."},
    {"industry",     "/ˈɪn.də.stri/",    "n.",      "工业；行业；勤奋",               "Modern industry relies on sensors."},
    {"inequality",   "/ˌɪn.ɪˈkwɑː.lə.ti/","n.",     "不等式；不平等",                 "Flip the sign when multiplying by -1."},
    {"infer",        "/ɪnˈfɜːr/",        "v.",      "推断；推理",                     "What can we infer from paragraph 2?"},
    {"infinite",     "/ˈɪn.fə.nət/",     "adj.",    "无限的；无穷的",                 "There are infinite prime numbers."},
    {"influence",    "/ˈɪn.flu.əns/",    "n./v.",   "影响；势力",                     "Temperature influences reaction rate."},
    {"inform",       "/ɪnˈfɔːrm/",       "v.",      "通知；告知",                     "Toast banners inform the user."},
    {"information",  "/ˌɪn.fərˈmeɪ.ʃən/","n.",      "信息；资料",                     "Organize information logically."},
    {"initial",      "/ɪˈnɪʃ.əl/",       "adj.",    "初始的；最初的",                 "Given initial velocity v0 = 0."},
    {"input",        "/ˈɪn.pʊt/",        "n./v.",   "输入；投入",                     "Touch and scan are primary inputs."},
    {"inside",       "/ɪnˈsaɪd/",        "prep./n.","在……里面；内部",                "Angles inside a triangle sum to 180."},
    {"insight",      "/ˈɪn.saɪt/",       "n.",      "洞察力；深刻理解",               "A good diagram brings instant insight."},
    {"insist",       "/ɪnˈsɪst/",        "v.",      "坚持；坚决要求",                 "Insist on clean verification."},
    {"inspect",      "/ɪnˈspekt/",       "v.",      "检查；审视",                     "Inspect rendered UI screenshots."},
    {"inspire",      "/ɪnˈspaɪər/",      "v.",      "激励；启发",                     "Great books inspire lifelong curiosity."},
    {"install",      "/ɪnˈstɔːl/",       "v.",      "安装；设置",                     "Install apps using a7-pkg."},
    {"instance",     "/ˈɪn.stəns/",      "n.",      "例子；实例",                     "For instance, consider n = 1."},
    {"instant",      "/ˈɪn.stənt/",      "adj./n.", "即时的；瞬间",                   "Instant lookup works offline."},
    {"instead",      "/ɪnˈsted/",        "adv.",    "反而；代替",                     "Use streaming instead of waiting."},
    {"institute",    "/ˈɪn.stə.tuːt/",   "n.",      "学院；研究所",                   "Research institutes publish papers."},
    {"instruct",     "/ɪnˈstrʌkt/",      "v.",      "指导；指示；教授",               "Follow the instructions carefully."},
    {"instrument",   "/ˈɪn.strə.mənt/",  "n.",      "仪器；乐器；工具",               "Calibrate measuring instruments."},
    {"integer",      "/ˈɪn.tə.dʒər/",    "n.",      "整数",                           "Let n be a positive integer."},
    {"integral",     "/ˈɪn.tə.ɡrəl/",    "n./adj.", "积分；完整的",                   "Integral gives area under a curve."},
    {"integrate",    "/ˈɪn.tə.ɡreɪt/",   "v.",      "整合；积分；融合",               "Integrate scan, dict, and AI."},
    {"intelligent",  "/ɪnˈtel.ə.dʒənt/", "adj.",    "智能的；聪明的",                 "An intelligent tutor guides thinking."},
    {"intend",       "/ɪnˈtend/",        "v.",      "打算；意指",                     "Read what the question intends."},
    {"intense",      "/ɪnˈtens/",        "adj.",    "强烈的；紧张的",                 "Short intense focus beats long drift."},
    {"interact",     "/ˌɪn.tərˈækt/",    "v.",      "互动；相互作用",                 "Charges interact via Coulomb force."},
    {"interest",     "/ˈɪn.trəst/",      "n./v.",   "兴趣；利息；使感兴趣",           "Interest is the best teacher."},
    {"interface",    "/ˈɪn.tər.feɪs/",   "n.",      "界面；接口",                     "Keep the user interface crisp."},
    {"internal",     "/ɪnˈtɜːr.nəl/",    "adj.",    "内部的；体内的",                 "Internal energy rises with heat."},
    {"internet",     "/ˈɪn.tər.net/",    "n.",      "互联网；因特网",                 "Offline mode needs no internet."},
    {"interpret",    "/ɪnˈtɜːr.prət/",   "v.",      "解释；口译；理解",               "Interpret the slope physically."},
    {"interval",     "/ˈɪn.tər.vəl/",    "n.",      "区间；间隔",                     "Find maxima on the closed interval."},
    {"into",         "/ˈɪn.tuː/",        "prep.",   "进入；变成",                     "Split text into clean lines."},
    {"introduce",    "/ˌɪn.trəˈduːs/",   "v.",      "介绍；引入",                     "Introduce an auxiliary variable."},
    {"invent",       "/ɪnˈvent/",        "v.",      "发明；创造",                     "Necessity helps invent new tools."},
    {"inverse",      "/ˈɪn.vɜːrs/",      "adj./n.", "逆的；反的；反函数",             "Logarithm is the inverse of power."},
    {"investigate",  "/ɪnˈves.tə.ɡeɪt/", "v.",      "调查；研究",                     "Investigate the root cause first."},
    {"involve",      "/ɪnˈvɑːlv/",       "v.",      "涉及；包含；使参与",             "This proof involves two lemmas."},
    {"ion",          "/ˈaɪ.ɑːn/",        "n.",      "离子",                           "Sodium forms a positive Na+ ion."},
    {"iron",         "/aɪərn/",          "n.",      "铁；熨斗",                       "Iron rusts in moist air."},
    {"island",       "/ˈaɪ.lənd/",       "n.",      "岛；岛屿",                       "The music pill acts like an island."},
    {"isolate",      "/ˈaɪ.sə.leɪt/",    "v.",      "隔离；分离",                     "Isolate x on the left-hand side."},
    {"issue",        "/ˈɪʃ.uː/",         "n./v.",   "问题；议题；发行",               "Fix one issue cleanly at a time."},
    {"item",         "/ˈaɪ.təm/",        "n.",      "项目；条目；物品",               "Tap any item to preview."},
    {"join",         "/dʒɔɪn/",          "v.",      "加入；连接",                     "Join lines with spaces or newlines."},
    {"journey",      "/ˈdʒɜːr.ni/",      "n.",      "旅程；历程",                     "Learning is a lifelong journey."},
    {"judge",        "/dʒʌdʒ/",          "v./n.",   "判断；评判；法官",               "Judge claims by solid proof."},
    {"jump",         "/dʒʌmp/",          "v./n.",   "跳；跳转",                       "Jump directly to any page."},
    {"just",         "/dʒʌst/",          "adv./adj.","刚刚；仅仅；公正的",            "Just press the scan tip gently."},
    {"keep",         "/kiːp/",           "v.",      "保持；保留；继续",               "Keep memory usage lean."},
    {"kernel",       "/ˈkɜːr.nəl/",      "n.",      "内核；核心",                     "Linux kernel 5.10 drives RV1106."},
    {"key",          "/kiː/",            "n./adj.", "钥匙；按键；关键的",             "Review the key points before sleep."},
    {"kind",         "/kaɪnd/",          "n./adj.", "种类；友善的",                   "Classify each stroke kind."},
    {"kinetic",      "/kɪˈnet.ɪk/",      "adj.",    "动能的；运动的",                 "Kinetic energy equals 1/2 m v^2."},
    {"know",         "/noʊ/",            "v.",      "知道；了解；认识",               "Know the limits of each formula."},
    {"knowledge",    "/ˈnɑː.lɪdʒ/",      "n.",      "知识；学问",                     "Connect new knowledge to old."},
    {"label",        "/ˈleɪ.bəl/",       "n./v.",   "标签；标记",                     "Label both axes on your plot."},
    {"labor",        "/ˈleɪ.bər/",       "n.",      "劳动；努力",                     "Careful labor builds great software."},
    {"lack",         "/læk/",            "n./v.",   "缺乏；不足",                     "Lack of sleep hurts recall."},
    {"land",         "/lænd/",           "n./v.",   "陆地；土地；着陆",               "Land the spacecraft softly."},
    {"language",     "/ˈlæŋ.ɡwɪdʒ/",     "n.",      "语言",                           "C is a fast systems language."},
    {"large",        "/lɑːrdʒ/",         "adj.",    "大的；大量的",                   "Avoid large stack arrays."},
    {"last",         "/læst/",           "adj./v.", "最后的；上一个；持续",           "Undo the last scanned stroke."},
    {"late",         "/leɪt/",           "adj./adv.","迟的；晚的；最近的",            "Better late than never."},
    {"later",        "/ˈleɪ.tər/",       "adv.",    "后来；稍后",                     "Save notes to review later."},
    {"launch",       "/lɔːntʃ/",         "v./n.",   "启动；发射；发布",               "Tap any card to launch an app."},
    {"law",          "/lɔː/",            "n.",      "定律；法律；法则",               "Newton's three laws of motion."},
    {"layer",        "/ˈleɪ.ər/",        "n.",      "层；图层",                       "The top layer hosts floating pills."},
    {"layout",       "/ˈleɪ.aʊt/",       "n.",      "布局；排版",                     "Design a clean 640x172 layout."},
    {"lead",         "/liːd/",           "v./n.",   "领导；导致；铅",                 "Good questions lead to breakthroughs."},
    {"learn",        "/lɜːrn/",          "v.",      "学习；得知",                     "Learn actively by testing yourself."},
    {"least",        "/liːst/",          "adj./adv.","最少的；至少",                  "Find the least common multiple."},
    {"leave",        "/liːv/",           "v./n.",   "离开；留下；假期",               "Leave generous touch padding."},
    {"lecture",      "/ˈlek.tʃər/",      "n./v.",   "讲座；讲课",                     "Summarize the lecture in 3 bullets."},
    {"left",         "/left/",           "adj./n.", "左边的；剩余的",                 "Swipe from the left edge to go back."},
    {"legal",        "/ˈliː.ɡəl/",       "adj.",    "合法的；法律的",                 "Use only legal open-source licenses."},
    {"length",       "/leŋθ/",           "n.",      "长度；时长",                     "Compute the arc length."},
    {"lens",         "/lenz/",           "n.",      "透镜；镜头",                     "A convex lens focuses light."},
    {"less",         "/les/",            "det./adv.","更少的；减去",                  "Use less RAM with static tables."},
    {"lesson",       "/ˈles.ən/",        "n.",      "课；教训",                       "Every bug teaches a useful lesson."},
    {"let",          "/let/",            "v.",      "让；设（未知数）",               "Let x be the unknown speed."},
    {"letter",       "/ˈlet.ər/",        "n.",      "字母；信",                       "Match letters case-insensitively."},
    {"level",        "/ˈlev.əl/",        "n./adj.", "水平；等级；电平",               "Check battery charge level."},
    {"library",      "/ˈlaɪ.brer.i/",    "n.",      "图书馆；程序库",                 "liba7hal is our core C library."},
    {"lie",          "/laɪ/",            "v./n.",   "位于；躺；说谎",                 "All three points lie on one line."},
    {"life",         "/laɪf/",           "n.",      "生命；生活；寿命",               "Save battery life with auto-sleep."},
    {"lift",         "/lɪft/",           "v./n.",   "抬起；升力；电梯",               "Lift the pen to finish the stroke."},
    {"light",        "/laɪt/",           "n./adj.", "光；灯；轻的；浅的",             "Scan LED provides steady light."},
    {"like",         "/laɪk/",           "v./prep.","喜欢；像；类似",                "Combine like terms in polynomials."},
    {"likely",       "/ˈlaɪk.li/",       "adj.",    "可能的；很可能",                 "Check the most likely cause first."},
    {"limit",        "/ˈlɪm.ɪt/",        "n./v.",   "极限；限制；限度",               "Compute the limit as x goes to 0."},
    {"line",         "/laɪn/",           "n.",      "线；直线；行",                   "Multi-line mode joins several lines."},
    {"linear",       "/ˈlɪn.i.ər/",      "adj.",    "线性的；一次的",                 "y = mx + b is a linear function."},
    {"link",         "/lɪŋk/",           "n./v.",   "链接；连接",                     "Link each note to its scan PNG."},
    {"liquid",       "/ˈlɪk.wɪd/",       "n./adj.", "液体；液态的",                   "Water is liquid at room temperature."},
    {"list",         "/lɪst/",           "n./v.",   "列表；清单；列出",               "List all installed packages."},
    {"listen",       "/ˈlɪs.ən/",        "v.",      "听；倾听",                       "Listen to standard pronunciation."},
    {"literature",   "/ˈlɪt.ər.ə.tʃər/", "n.",      "文学；文献",                     "World literature broadens empathy."},
    {"little",       "/ˈlɪt.əl/",        "adj./adv.","小的；少许",                    "A little progress daily adds up."},
    {"live",         "/lɪv/",            "v./adj.", "生活；居住；实时的",             "View live CPU and RAM graphs."},
    {"load",         "/loʊd/",           "v./n.",   "加载；负载；负荷",               "Load custom dictionaries lazily."},
    {"local",        "/ˈloʊ.kəl/",       "adj.",    "本地的；局部的",                 "Local NPU OCR needs zero Wi-Fi."},
    {"locate",       "/ˈloʊ.keɪt/",      "v.",      "定位；查找位置",                 "Locate the local minimum of f(x)."},
    {"lock",         "/lɑːk/",           "v./n.",   "锁定；锁",                       "Use mutex locks across threads."},
    {"log",          "/lɔːɡ/",           "n./v.",   "对数；日志；记录",               "log10(100) equals 2."},
    {"logic",        "/ˈlɑː.dʒɪk/",      "n.",      "逻辑；逻辑学",                   "Check every step for clear logic."},
    {"long",         "/lɔːŋ/",           "adj./adv.","长的；长久的",                  "Stitch long paragraphs smoothly."},
    {"look",         "/lʊk/",            "v./n.",   "看；查找；外观",                 "Look up unfamiliar words instantly."},
    {"loop",         "/luːp/",           "n./v.",   "循环；回路",                     "Keep the main UI loop smooth."},
    {"lose",         "/luːz/",           "v.",      "失去；丢失；输掉",               "Never lose unsaved notes."},
    {"loss",         "/lɔːs/",           "n.",      "损失；损耗",                     "PNG is a lossless image format."},
    {"lot",          "/lɑːt/",           "n.",      "许多；大量",                     "Practice solves a lot of confusion."},
    {"loud",         "/laʊd/",           "adj.",    "大声的；响亮的",                 "Read English sentences out loud."},
    {"love",         "/lʌv/",            "v./n.",   "爱；热爱",                       "Love learning new things daily."},
    {"low",          "/loʊ/",            "adj.",    "低的；浅的；低功耗的",           "Alert user on low battery."},
    {"machine",      "/məˈʃiːn/",        "n.",      "机器；机械",                     "Simple machines multiply force."},
    {"magnet",       "/ˈmæɡ.nət/",       "n.",      "磁铁；磁体",                     "Every magnet has N and S poles."},
    {"magnitude",    "/ˈmæɡ.nə.tuːd/",   "n.",      "大小；量级；模长",               "Find the magnitude of vector v."},
    {"main",         "/meɪn/",           "adj.",    "主要的；核心的",                 "Grasp the main argument first."},
    {"maintain",     "/meɪnˈteɪn/",      "v.",      "维持；维护；保养",               "Maintain clean git commit history."},
    {"major",        "/ˈmeɪ.dʒər/",      "adj./n.", "主要的；重大的；专业",           "Solve major issues before polish."},
    {"make",         "/meɪk/",           "v.",      "制作；使；构成",                 "Make complex ideas simple."},
    {"man",          "/mæn/",            "n.",      "男人；人类",                     "Science serves all mankind."},
    {"manage",       "/ˈmæn.ɪdʒ/",       "v.",      "管理；设法做到",                 "Manage apps and storage cleanly."},
    {"manner",       "/ˈmæn.ər/",        "n.",      "方式；态度；礼貌",               "Present data in a clear manner."},
    {"manual",       "/ˈmæn.ju.əl/",     "adj./n.", "手动的；手册",                   "Manual LED toggle works anytime."},
    {"many",         "/ˈmen.i/",         "det.",    "许多的",                         "Many problems share one pattern."},
    {"map",          "/mæp/",            "n./v.",   "地图；映射",                     "Map each word to its definition."},
    {"margin",       "/ˈmɑːr.dʒɪn/",     "n.",      "页边距；余量；利润",             "Trim dark margins cleanly."},
    {"mark",         "/mɑːrk/",          "n./v.",   "标记；分数；标出",               "Mark mastered cards as done."},
    {"market",       "/ˈmɑːr.kət/",      "n.",      "市场；行情",                     "Study market equilibrium curves."},
    {"mass",         "/mæs/",            "n.",      "质量；大量",                     "Mass is measured in kilograms."},
    {"master",       "/ˈmæs.tər/",       "v./n.",   "掌握；精通；大师",               "Review until you master every card."},
    {"match",        "/mætʃ/",           "v./n.",   "匹配；相配；比赛",               "Match prefix queries instantly."},
    {"material",     "/məˈtɪr.i.əl/",    "n./adj.", "材料；物质；资料",               "Organize study materials by topic."},
    {"math",         "/mæθ/",            "n.",      "数学",                           "Enable math mode for LaTeX output."},
    {"matrix",       "/ˈmeɪ.trɪks/",     "n.",      "矩阵；基质",                     "Multiply a 2x2 matrix carefully."},
    {"matter",       "/ˈmæt.ər/",        "n./v.",   "物质；事情；要紧",               "Matter exists in solid, liquid, gas."},
    {"maximum",      "/ˈmæk.sə.məm/",    "n./adj.", "最大值；最大的",                 "Find the maximum value of f(x)."},
    {"may",          "/meɪ/",            "v.",      "可能；可以",                     "You may switch models in ai.conf."},
    {"mean",         "/miːn/",           "v./n.",   "意思是；平均数；意味着",         "Compute the arithmetic mean."},
    {"meaning",      "/ˈmiː.nɪŋ/",       "n.",      "意思；含义；意义",               "Check both literal and context meaning."},
    {"measure",      "/ˈmeʒ.ər/",        "v./n.",   "测量；度量；措施",               "Measure execution time in ms."},
    {"mechanism",    "/ˈmek.ə.nɪz.əm/",  "n.",      "机制；机理；机械装置",           "Understand the reaction mechanism."},
    {"media",        "/ˈmiː.di.ə/",      "n.",      "媒体；介质",                     "Sound needs a medium to travel."},
    {"medical",      "/ˈmed.ɪ.kəl/",     "adj.",    "医学的；医疗的",                 "Medical breakthroughs save lives."},
    {"medium",       "/ˈmiː.di.əm/",     "n./adj.", "介质；中等的",                   "Light bends entering a denser medium."},
    {"meet",         "/miːt/",           "v.",      "遇见；满足；相交",               "Two non-parallel lines meet once."},
    {"member",       "/ˈmem.bər/",       "n.",      "成员；元素",                     "Every member of S satisfies P(x)."},
    {"memory",       "/ˈmem.ər.i/",      "n.",      "记忆；内存",                     "Spaced repetition boosts memory."},
    {"mental",       "/ˈmen.təl/",       "adj.",    "心理的；心算的；脑力的",         "Mental arithmetic checks estimates."},
    {"mention",      "/ˈmen.ʃən/",       "v./n.",   "提及；提到",                     "Did the text mention a catalyst?"},
    {"merge",        "/mɜːrdʒ/",         "v.",      "合并；融合",                     "Merge overlapping scan lines."},
    {"message",      "/ˈmes.ɪdʒ/",       "n.",      "消息；信息",                     "Send chat messages to OpenAI API."},
    {"metal",        "/ˈmet.əl/",        "n.",      "金属",                           "Copper is a ductile metal."},
    {"meter",        "/ˈmiː.tər/",       "n.",      "米；仪表",                       "One kilometer equals 1000 meters."},
    {"method",       "/ˈmeθ.əd/",        "n.",      "方法；办法",                     "Choose the cleanest proof method."},
    {"metric",       "/ˈmet.rɪk/",       "n./adj.", "指标；公制的；度量",             "Use metric SI units consistently."},
    {"middle",       "/ˈmɪd.əl/",        "n./adj.", "中间；中部的",                   "Find the middle point of AB."},
    {"might",        "/maɪt/",           "v./n.",   "可能；也许；力量",               "It might need an auxiliary line."},
    {"mile",         "/maɪl/",           "n.",      "英里",                           "A thousand-mile journey starts small."},
    {"million",      "/ˈmɪl.jən/",       "num.",    "百万",                           "Light travels 300 million m/s."},
    {"mind",         "/maɪnd/",          "n./v.",   "头脑；思维；介意",               "Keep an open and critical mind."},
    {"minimum",      "/ˈmɪn.ə.məm/",     "n./adj.", "最小值；最小的",                 "Find the global minimum of g(x)."},
    {"minor",        "/ˈmaɪ.nər/",       "adj.",    "次要的；较小的",                 "Polish minor UI details last."},
    {"minus",        "/ˈmaɪ.nəs/",       "prep./n.","减去；负号",                    "Five minus three equals two."},
    {"minute",       "/ˈmɪn.ɪt/",        "n.",      "分钟；微小的",                   "Review cards for five minutes."},
    {"mirror",       "/ˈmɪr.ər/",        "n./v.",   "镜子；反射；镜像",               "Plane mirrors form virtual images."},
    {"miss",         "/mɪs/",            "v.",      "错过；漏掉；想念",               "Don't miss hidden constraints."},
    {"mistake",      "/mɪˈsteɪk/",       "n./v.",   "错误；错题；弄错",               "Save every mistake to review later."},
    {"mix",          "/mɪks/",           "v./n.",   "混合；搅拌",                     "Mix theory with practice."},
    {"mode",         "/moʊd/",           "n.",      "模式；方式；众数",               "Switch to scientific calculator mode."},
    {"model",        "/ˈmɑː.dəl/",       "n./v.",   "模型；型号；建模",               "Configure your preferred AI model."},
    {"modern",       "/ˈmɑː.dərn/",      "adj.",    "现代的；近代的",                 "Modern physics includes relativity."},
    {"modify",       "/ˈmɑː.də.faɪ/",    "v.",      "修改；修饰",                     "Adverbs modify verbs or adjectives."},
    {"module",       "/ˈmɑː.dʒuːl/",     "n.",      "模块；组件",                     "Keep each C module focused."},
    {"molecule",     "/ˈmɑː.lə.kjuːl/",  "n.",      "分子",                           "A water molecule is H2O."},
    {"moment",       "/ˈmoʊ.mənt/",      "n.",      "时刻；瞬间；力矩",               "Enjoy the aha moment in math."},
    {"momentum",     "/moʊˈmen.təm/",    "n.",      "动量；势头",                     "Momentum equals mass times velocity."},
    {"money",        "/ˈmʌn.i/",         "n.",      "钱；货币",                       "Time is more valuable than money."},
    {"monitor",      "/ˈmɑː.nə.tər/",    "v./n.",   "监控；监视器",                   "System monitor shows CPU and NPU."},
    {"month",        "/mʌnθ/",           "n.",      "月；月份",                       "Track your progress month by month."},
    {"moon",         "/muːn/",           "n.",      "月亮；卫星",                     "The moon drives ocean tides."},
    {"moral",        "/ˈmɔːr.əl/",       "adj./n.", "道德的；寓意",                   "What is the moral of the fable?"},
    {"more",         "/mɔːr/",           "det./adv.","更多的；更",                    "Read more to write better."},
    {"morning",      "/ˈmɔːr.nɪŋ/",      "n.",      "早晨；上午",                     "Morning is ideal for memorizing."},
    {"most",         "/moʊst/",          "det./adv.","最多的；最；大多数",            "Focus on the most frequent words."},
    {"motion",       "/ˈmoʊ.ʃən/",       "n.",      "运动；移动",                     "Uniform motion has constant velocity."},
    {"motivate",     "/ˈmoʊ.tə.veɪt/",   "v.",      "激励；激发",                     "Small wins motivate steady study."},
    {"motor",        "/ˈmoʊ.tər/",       "n.",      "马达；电动机",                   "Electric motors turn current into motion."},
    {"mount",        "/maʊnt/",          "v./n.",   "挂载；安装；山峰",               "Mount /userdisk cleanly at boot."},
    {"mountain",     "/ˈmaʊn.tən/",      "n.",      "山；山脉",                       "Climb one step up the mountain."},
    {"mouse",        "/maʊs/",           "n.",      "老鼠；鼠标",                     "Touch replaces a mouse on pen OS."},
    {"move",         "/muːv/",           "v./n.",   "移动；感动；步骤",               "Move the pen smoothly across text."},
    {"much",         "/mʌtʃ/",           "det./adv.","许多；非常",                    "How much energy is released?"},
    {"multiple",     "/ˈmʌl.tə.pəl/",    "adj./n.", "多个的；倍数",                   "Supports multiple AI providers."},
    {"multiply",     "/ˈmʌl.tə.plaɪ/",   "v.",      "乘；相乘；倍增",                 "Multiply both sides by 2."},
    {"music",        "/ˈmjuː.zɪk/",      "n.",      "音乐；乐曲",                     "Play soft music while reviewing."},
    {"must",         "/mʌst/",           "v.",      "必须；一定",                     "Denominator must never be zero."},
    {"mutual",       "/ˈmjuː.tʃu.əl/",   "adj.",    "相互的；共同的",                 "Action and reaction are mutual."},
    {"name",         "/neɪm/",           "n./v.",   "名字；命名",                     "Give variables meaningful names."},
    {"narrow",       "/ˈner.oʊ/",        "adj./v.", "窄的；缩小范围",                 "Narrow down the root cause."},
    {"nation",       "/ˈneɪ.ʃən/",       "n.",      "国家；民族",                     "Education strengthens a nation."},
    {"native",       "/ˈneɪ.tɪv/",       "adj./n.", "原生的；本地的；母语的",         "Native C LVGL runs blazingly fast."},
    {"natural",      "/ˈnætʃ.ər.əl/",    "adj.",    "自然的；天然的",                 "Natural log uses base e."},
    {"nature",       "/ˈneɪ.tʃər/",      "n.",      "自然；本质；性质",               "Study the nature of light."},
    {"near",         "/nɪr/",            "prep./adj.","靠近；接近的",                 "Avoid cutting text near edges."},
    {"necessary",    "/ˈnes.ə.ser.i/",   "adj.",    "必要的；必需的",                 "Distinguish necessary vs sufficient."},
    {"need",         "/niːd/",           "v./n.",   "需要；需求",                     "Need help? Ask the AI tutor."},
    {"negative",     "/ˈneɡ.ə.tɪv/",     "adj./n.", "负的；消极的；否定的",           "Watch out for negative signs."},
    {"neighbor",     "/ˈneɪ.bər/",       "n.",      "邻居；相邻元素",                 "Compare each pixel with neighbors."},
    {"neither",      "/ˈniː.ðər/",       "det./conj.","两者都不",                     "Neither statement is false."},
    {"nerve",        "/nɜːrv/",          "n.",      "神经；勇气",                     "Nerve impulses travel rapidly."},
    {"net",          "/net/",            "n./adj.", "网络；净（值）",                 "Find the net force on the block."},
    {"network",      "/ˈnet.wɜːrk/",     "n.",      "网络；神经网络",                 "NPU accelerates neural networks."},
    {"neutral",      "/ˈnuː.trəl/",      "adj.",    "中性的；中立的",                 "Pure water has a neutral pH of 7."},
    {"never",        "/ˈnev.ər/",        "adv.",    "从不；绝不",                     "Never touch Slot A partitions."},
    {"new",          "/nuː/",            "adj.",    "新的；崭新的",                   "Add a new word to flashcards."},
    {"news",         "/nuːz/",           "n.",      "新闻；消息",                     "Read short English news daily."},
    {"next",         "/nekst/",          "adj./adv.","下一个；紧接着",                "Move to the next flashcard."},
    {"nice",         "/naɪs/",           "adj.",    "美好的；友好的",                 "A nice UI feels effortless."},
    {"night",        "/naɪt/",           "n.",      "夜晚；夜间",                     "Night mode reduces eye strain."},
    {"nitrogen",     "/ˈnaɪ.trə.dʒən/",  "n.",      "氮；氮气",                       "Air is 78 percent nitrogen."},
    {"noise",        "/nɔɪz/",           "n.",      "噪声；噪音",                     "Median filter reduces scan noise."},
    {"none",         "/nʌn/",            "pron.",   "没有一个；全无",                 "None of the tests failed."},
    {"normal",       "/ˈnɔːr.məl/",      "adj./n.", "正常的；法线；正态的",           "Normal force acts perpendicular."},
    {"north",        "/nɔːrθ/",          "n./adj.", "北方；北部的",                   "A compass needle points north."},
    {"not",          "/nɑːt/",           "adv.",    "不；没有",                       "Do not skip edge-case checks."},
    {"note",         "/noʊt/",           "n./v.",   "笔记；注释；注意",               "Save scanned questions as notes."},
    {"nothing",      "/ˈnʌθ.ɪŋ/",        "pron.",   "没有什么；无",                   "Nothing beats daily practice."},
    {"notice",       "/ˈnoʊ.tɪs/",       "v./n.",   "注意到；通知",                   "Notice the symmetry in the curve."},
    {"notion",       "/ˈnoʊ.ʃən/",       "n.",      "概念；观念；想法",               "Clarify the notion of continuity."},
    {"noun",         "/naʊn/",           "n.",      "名词",                           "Identify the subject noun."},
    {"novel",        "/ˈnɑː.vəl/",       "n./adj.", "小说；新颖的",                   "Read a classic English novel."},
    {"now",          "/naʊ/",            "adv.",    "现在；立刻",                     "Sync system clock right now."},
    {"nuclear",      "/ˈnuː.kli.ər/",    "adj.",    "核的；原子核的",                 "Nuclear fusion powers the Sun."},
    {"nucleus",      "/ˈnuː.kli.əs/",    "n.",      "原子核；细胞核",                 "Protons reside in the nucleus."},
    {"number",       "/ˈnʌm.bər/",       "n.",      "数字；数量；编号",               "Check real vs complex numbers."},
    {"numerous",     "/ˈnuː.mər.əs/",    "adj.",    "众多的；许多的",                 "Numerous examples clarify rules."},
    {"object",       "/ˈɑːb.dʒɪkt/",     "n./v.",   "物体；对象；宾语；反对",         "Every LVGL widget is an object."},
    {"objective",    "/əbˈdʒek.tɪv/",    "n./adj.", "目标；客观的",                   "State the experimental objective."},
    {"observe",      "/əbˈzɜːrv/",       "v.",      "观察；观测；遵守",               "Observe carefully before concluding."},
    {"obtain",       "/əbˈteɪn/",        "v.",      "获得；得到",                     "Obtain x by dividing both sides."},
    {"obvious",      "/ˈɑːb.vi.əs/",     "adj.",    "明显的；显而易见的",             "Don't skip obvious-looking steps."},
    {"occasion",     "/əˈkeɪ.ʒən/",      "n.",      "场合；时机",                     "Review vocabulary on every occasion."},
    {"occupy",       "/ˈɑːk.jə.paɪ/",    "v.",      "占据；占用",                     "Static tables occupy zero heap."},
    {"occur",        "/əˈkɜːr/",         "v.",      "发生；出现",                     "When does resonance occur?"},
    {"ocean",        "/ˈoʊ.ʃən/",        "n.",      "海洋；大洋",                     "Oceans cover 71% of Earth."},
    {"odd",          "/ɑːd/",            "adj.",    "奇数的；奇怪的",                 "f(-x) = -f(x) defines an odd function."},
    {"offer",        "/ˈɔː.fər/",        "v./n.",   "提供；主动提出",                 "Offline dict offers instant help."},
    {"office",       "/ˈɔː.fɪs/",        "n.",      "办公室；职务",                   "Organize work like a tidy office."},
    {"official",     "/əˈfɪʃ.əl/",       "adj./n.", "官方的；正式的",                 "Read official API documentation."},
    {"often",        "/ˈɔːf.ən/",        "adv.",    "经常；常常",                     "Review tricky words often."},
    {"oil",          "/ɔɪl/",            "n.",      "油；石油",                       "Oil floats on top of water."},
    {"old",          "/oʊld/",           "adj.",    "老的；旧的",                     "Clean old cache files safely."},
    {"omit",         "/oʊˈmɪt/",         "v.",      "省略；遗漏",                     "Omit temperature when negative."},
    {"once",         "/wʌns/",           "adv./conj.","一次；曾经；一旦",             "Once synced, time stays accurate."},
    {"one",          "/wʌn/",            "num.",    "一；一个",                       "Solve one step at a time."},
    {"only",         "/ˈoʊn.li/",        "adv./adj.","仅仅；唯一的",                  "Only one root lies in [0, 1]."},
    {"open",         "/ˈoʊ.pən/",        "v./adj.", "打开；开放的；开（区间）",       "Open /userdisk notes in Reader."},
    {"operate",      "/ˈɑː.pə.reɪt/",    "v.",      "操作；运行；运算",               "Operate smoothly with one thumb."},
    {"operation",    "/ˌɑː.pəˈreɪ.ʃən/", "n.",      "运算；操作；手术",               "Order of operations matters."},
    {"opinion",      "/əˈpɪn.jən/",      "n.",      "观点；意见",                     "Separate fact from opinion."},
    {"opportunity",  "/ˌɑː.pərˈtuː.nə.ti/","n.",    "机会；机遇",                     "Every mistake is a learning opportunity."},
    {"oppose",       "/əˈpoʊz/",         "v.",      "反对；对抗",                     "Drag opposes forward velocity."},
    {"opposite",     "/ˈɑː.pə.zət/",     "adj./n.", "相反的；对面的；对边",           "Sine equals opposite over hypotenuse."},
    {"optical",      "/ˈɑːp.tɪ.kəl/",    "adj.",    "光学的；视觉的",                 "Optical flow aligns scan strips."},
    {"optimize",     "/ˈɑːp.tə.maɪz/",   "v.",      "优化；使最优化",                 "Optimize code for ARMv7 NEON."},
    {"option",       "/ˈɑːp.ʃən/",       "n.",      "选项；选择",                     "Pick an option in Settings."},
    {"orbit",        "/ˈɔːr.bɪt/",       "n./v.",   "轨道；绕轨运行",                 "Planets move in elliptical orbits."},
    {"order",        "/ˈɔːr.dər/",       "n./v.",   "顺序；阶；命令；有序",           "Sort dictionary in ASCII order."},
    {"ordinary",     "/ˈɔːr.də.ner.i/",  "adj.",    "普通的；平常的",                 "Ordinary differential equations."},
    {"organ",        "/ˈɔːr.ɡən/",       "n.",      "器官；机构",                     "The brain is a vital organ."},
    {"organic",      "/ɔːrˈɡæn.ɪk/",     "adj.",    "有机的；器官的",                 "Organic compounds contain carbon."},
    {"organize",     "/ˈɔːr.ɡə.naɪz/",   "v.",      "组织；整理",                     "Organize mistakes by chapter."},
    {"origin",       "/ˈɔːr.ə.dʒɪn/",    "n.",      "原点；起源；出身",               "The line passes through the origin."},
    {"original",     "/əˈrɪdʒ.ə.nəl/",   "adj./n.", "原始的；原创的",                 "Keep the original scan intact."},
    {"other",        "/ˈʌð.ər/",         "adj./pron.","其他的；另一个",               "Try the other side of the card."},
    {"otherwise",    "/ˈʌð.ər.waɪz/",    "adv.",    "否则；除此之外",                 "Save changes, otherwise they are lost."},
    {"ought",        "/ɔːt/",            "v.",      "应该；应当",                     "We ought to check every edge case."},
    {"out",          "/aʊt/",            "adv.",    "出去；出来；用完",               "Work out the algebra step by step."},
    {"outcome",      "/ˈaʊt.kʌm/",       "n.",      "结果；成果",                     "List all equally likely outcomes."},
    {"outer",        "/ˈaʊ.tər/",        "adj.",    "外部的；外层的",                 "Outer electrons form chemical bonds."},
    {"outline",      "/ˈaʊt.laɪn/",      "n./v.",   "大纲；轮廓；概述",               "Outline key ideas before writing."},
    {"output",       "/ˈaʊt.pʊt/",       "n./v.",   "输出；产量",                     "Output clean JSON for tools."},
    {"outside",      "/ˌaʊtˈsaɪd/",      "prep./n.","在……外面；外部",                "Check roots outside the domain."},
    {"over",         "/ˈoʊ.vər/",        "prep./adv.","在……上方；超过；结束",         "Go over flashcards twice a week."},
    {"overall",      "/ˌoʊ.vərˈɔːl/",    "adj./adv.","总体的；全面地",                "Check overall system memory usage."},
    {"overcome",     "/ˌoʊ.vərˈkʌm/",    "v.",      "克服；战胜",                     "Overcome weak topics systematically."},
    {"overlap",      "/ˌoʊ.vərˈlæp/",    "v./n.",   "重叠；交集",                     "Crop overlapping stitched rows."},
    {"own",          "/oʊn/",            "adj./v.", "自己的；拥有",                   "Write summaries in your own words."},
    {"oxygen",       "/ˈɑːk.sə.dʒən/",   "n.",      "氧；氧气",                       "Oxygen supports respiration."},
    {"pack",         "/pæk/",            "v./n.",   "打包；包裹",                     "Pack third-party apps as .a7pkg."},
    {"package",      "/ˈpæk.ɪdʒ/",       "n.",      "包；软件包",                     "a7-pkg installs app packages."},
    {"page",         "/peɪdʒ/",          "n.",      "页；页面",                       "Reader remembers your last page."},
    {"pain",         "/peɪn/",           "n.",      "疼痛；苦恼",                     "No pain, no gain."},
    {"pair",         "/per/",            "n./v.",   "一对；配对",                     "An ordered pair (x, y)."},
    {"paper",        "/ˈpeɪ.pər/",       "n.",      "纸；试卷；论文",                 "Estimate paper background brightness."},
    {"paragraph",    "/ˈpær.ə.ɡræf/",    "n.",      "段落",                           "Preserve paragraph breaks in scan."},
    {"parallel",     "/ˈpær.ə.lel/",     "adj./n.", "平行的；并联的；并行",           "Parallel lines have equal slopes."},
    {"parameter",    "/pəˈræm.ə.tər/",   "n.",      "参数；参量",                     "Tune temperature parameter cleanly."},
    {"parent",       "/ˈper.ənt/",       "n.",      "父母；父级",                     "Child widgets inherit parent style."},
    {"part",         "/pɑːrt/",          "n./v.",   "部分；零件；角色",               "Solve each part of the problem."},
    {"particle",     "/ˈpɑːr.tɪ.kəl/",   "n.",      "粒子；微粒",                     "A particle moves along the x-axis."},
    {"particular",   "/pərˈtɪk.jə.lər/", "adj.",    "特定的；特别的",                 "Pay attention to this particular case."},
    {"partner",      "/ˈpɑːrt.nər/",     "n.",      "伙伴；搭档",                     "Practice dialogue with a partner."},
    {"pass",         "/pæs/",            "v./n.",   "通过；传递；经过",               "All unit tests must pass."},
    {"passage",      "/ˈpæs.ɪdʒ/",       "n.",      "短文；段落；通道",               "Read the passage for main ideas."},
    {"past",         "/pæst/",           "adj./n.", "过去的；过去；经过",             "Review past mistakes regularly."},
    {"path",         "/pæθ/",            "n.",      "路径；小路；轨迹",               "Work depends on path for friction."},
    {"patient",      "/ˈpeɪ.ʃənt/",      "adj./n.", "耐心的；病人",                   "Be patient when debugging C code."},
    {"pattern",      "/ˈpæt.ərn/",       "n.",      "模式；规律；图案",               "Spot the pattern in the sequence."},
    {"pause",        "/pɔːz/",           "v./n.",   "暂停；停顿",                     "Pause the Pomodoro timer anytime."},
    {"pay",          "/peɪ/",            "v./n.",   "支付；付出；注意",               "Pay attention to significant figures."},
    {"peace",        "/piːs/",           "n.",      "和平；平静",                     "Study in peace and quiet."},
    {"peak",         "/piːk/",           "n./v.",   "峰值；顶点",                     "Find the peak amplitude of the wave."},
    {"pen",          "/pen/",            "n.",      "笔；词典笔",                     "Press the pen gently to scan."},
    {"pending",      "/ˈpen.dɪŋ/",       "adj.",    "待处理的；未决的",               "Multi-line scan is still pending."},
    {"people",       "/ˈpiː.pəl/",       "n.",      "人们；民族",                     "Technology helps people learn."},
    {"per",          "/pɜːr/",           "prep.",   "每；每一",                       "Meters per second measures speed."},
    {"percent",      "/pərˈsent/",       "n.",      "百分比；百分之……",               "Battery is at 85 percent."},
    {"perfect",      "/ˈpɜːr.fekt/",     "adj.",    "完美的；完全的",                 "16 is a perfect square."},
    {"perform",      "/pərˈfɔːrm/",      "v.",      "执行；表现；表演",               "Perform operations in strict order."},
    {"perhaps",      "/pərˈhæps/",       "adv.",    "也许；大概",                     "Perhaps a sketch makes it obvious."},
    {"period",       "/ˈpɪr.i.əd/",      "n.",      "周期；时期；句号",               "The period of sin(x) is 2*pi."},
    {"permanent",    "/ˈpɜːr.mə.nənt/",  "adj.",    "永久的；持久的",                 "Save notes to permanent storage."},
    {"permit",       "/pərˈmɪt/",        "v./n.",   "允许；许可证",                   "Permissions protect sensitive files."},
    {"perpendicular","/ˌpɜːr.pənˈdɪk.jə.lər/","adj.","垂直的",                       "Perpendicular slopes multiply to -1."},
    {"persist",      "/pərˈsɪst/",       "v.",      "坚持；持久化",                   "Persist settings to prefs.conf."},
    {"person",       "/ˈpɜːr.sən/",      "n.",      "人；个人",                       "Every person learns at their pace."},
    {"personal",     "/ˈpɜːr.sən.əl/",   "adj.",    "个人的；私人的",                 "Build your personal wordbook."},
    {"perspective",  "/pərˈspek.tɪv/",   "n.",      "视角；观点；透视",               "Try viewing from a new perspective."},
    {"persuade",     "/pərˈsweɪd/",      "v.",      "说服；劝说",                     "Solid proof persuades everyone."},
    {"phase",        "/feɪz/",           "n.",      "阶段；相位；物相",               "Water changes phase at 100 C."},
    {"phenomenon",   "/fəˈnɑː.mə.nən/",  "n.",      "现象",                           "Explain the physical phenomenon."},
    {"philosophy",   "/fəˈlɑː.sə.fi/",   "n.",      "哲学；理念",                     "Unix philosophy favors small tools."},
    {"phone",        "/foʊn/",           "n.",      "电话；手机",                     "Use the pen without phone distractions."},
    {"photo",        "/ˈfoʊ.toʊ/",       "n.",      "照片；图片",                     "View scanned photos clearly."},
    {"phrase",       "/freɪz/",          "n.",      "短语；词组",                     "Learn phrases, not isolated words."},
    {"physical",     "/ˈfɪz.ɪ.kəl/",     "adj.",    "物理的；身体的；实体的",         "Physical keys respond reliably."},
    {"physics",      "/ˈfɪz.ɪks/",       "n.",      "物理学",                         "Physics links math to nature."},
    {"pick",         "/pɪk/",            "v.",      "挑选；拾起",                     "Pick a theme in Settings."},
    {"picture",      "/ˈpɪk.tʃər/",      "n.",      "图片；图画；情景",               "A picture clarifies geometry fast."},
    {"piece",        "/piːs/",           "n.",      "片；块；一篇",                   "Verify every piece of the puzzle."},
    {"pixel",        "/ˈpɪk.səl/",       "n.",      "像素",                           "Screen resolution is 640x172 pixels."},
    {"place",        "/pleɪs/",          "n./v.",   "地方；位置；放置",               "Round to the second decimal place."},
    {"plain",        "/pleɪn/",          "adj./n.", "纯文本的；清楚的；平原",         "Plain text works everywhere."},
    {"plan",         "/plæn/",           "n./v.",   "计划；方案；规划",               "Plan your revision schedule."},
    {"plane",        "/pleɪn/",          "n.",      "平面；飞机",                     "A triangle lies in a flat plane."},
    {"planet",       "/ˈplæn.ət/",       "n.",      "行星",                           "Eight planets orbit our Sun."},
    {"plant",        "/plænt/",          "n./v.",   "植物；工厂；种植",               "Plants convert CO2 into oxygen."},
    {"plastic",      "/ˈplæs.tɪk/",      "n./adj.", "塑料；可塑的",                   "Recycle plastic responsibly."},
    {"plate",        "/pleɪt/",          "n.",      "板块；盘子；极板",               "Tectonic plates drift slowly."},
    {"platform",     "/ˈplæt.fɔːrm/",    "n.",      "平台；站台",                     "A7-PenOS is a Linux app platform."},
    {"play",         "/pleɪ/",           "v./n.",   "播放；玩；戏剧",                 "Play back your voice recording."},
    {"please",       "/pliːz/",          "v./adv.", "请；使高兴",                     "Please check Wi-Fi connection."},
    {"plenty",       "/ˈplen.ti/",       "n.",      "大量；充足",                     "There is plenty of space on /userdisk."},
    {"plot",         "/plɑːt/",          "v./n.",   "绘制；坐标图；情节",             "Plot the curve on graph paper."},
    {"plus",         "/plʌs/",           "prep./n.","加；正号",                       "Three plus four equals seven."},
    {"poem",         "/ˈpoʊ.əm/",        "n.",      "诗；诗歌",                       "Recite a short poem aloud."},
    {"point",        "/pɔɪnt/",          "n./v.",   "点；要点；小数点；指向",         "Check the intersection point."},
    {"polar",        "/ˈpoʊ.lər/",       "adj.",    "极的；极坐标的",                 "Polar coordinates use (r, theta)."},
    {"policy",       "/ˈpɑː.lə.si/",     "n.",      "政策；策略",                     "Follow strict safety policies."},
    {"polish",       "/ˈpɑː.lɪʃ/",       "v./n.",   "打磨；润色；抛光",               "Polish the UI layout thoroughly."},
    {"pollute",      "/pəˈluːt/",        "v.",      "污染",                           "Clean energy does not pollute air."},
    {"polygon",      "/ˈpɑː.lɪ.ɡɑːn/",   "n.",      "多边形",                         "A hexagon is a six-sided polygon."},
    {"polynomial",   "/ˌpɑː.lɪˈnoʊ.mi.əl/","n.",    "多项式",                         "Factor the cubic polynomial."},
    {"pool",         "/puːl/",           "n.",      "池；水池；共享池",               "Reuse buffers from a fixed pool."},
    {"poor",         "/pʊr/",            "adj.",    "贫穷的；差的；不足的",           "Poor lighting blurs scanned ink."},
    {"popular",      "/ˈpɑː.pjə.lər/",   "adj.",    "流行的；受欢迎的",               "Pomodoro is a popular study technique."},
    {"population",   "/ˌpɑː.pjəˈleɪ.ʃən/","n.",     "人口；总体；种群",               "Sample data represents a population."},
    {"port",         "/pɔːrt/",          "n.",      "端口；港口",                     "USB-C port charges and runs ADB."},
    {"portion",      "/ˈpɔːr.ʃən/",      "n.",      "一部分；份额",                   "Study a manageable portion daily."},
    {"position",     "/pəˈzɪʃ.ən/",      "n./v.",   "位置；立场；定位",               "Velocity is the derivative of position."},
    {"positive",     "/ˈpɑː.zə.tɪv/",    "adj.",    "正的；积极的；确信的",           "Keep a positive learning mindset."},
    {"possess",      "/pəˈzes/",         "v.",      "拥有；具有",                     "Possess both depth and breadth."},
    {"possible",     "/ˈpɑː.sə.bəl/",    "adj.",    "可能的",                         "List all possible outcomes."},
    {"post",         "/poʊst/",          "n./v.",   "帖子；岗位；发送(POST)",         "Send JSON via HTTP POST."},
    {"potential",    "/pəˈten.ʃəl/",     "n./adj.", "势能；电势；潜力",               "Gravitational potential energy is mgh."},
    {"power",        "/ˈpaʊ.ər/",        "n./v.",   "功率；幂；电源；力量",           "2 to the power of 10 is 1024."},
    {"practical",    "/ˈpræk.tɪ.kəl/",   "adj.",    "实用的；实际的",                 "Build practical tools every day."},
    {"practice",     "/ˈpræk.tɪs/",      "n./v.",   "练习；实践",                     "Practice makes permanent."},
    {"praise",       "/preɪz/",          "v./n.",   "赞扬；表扬",                     "Praise genuine effort and rigor."},
    {"precise",      "/prɪˈsaɪs/",       "adj.",    "精确的；准确的",                 "Precise definitions prevent errors."},
    {"predict",      "/prɪˈdɪkt/",       "v.",      "预测；预言",                     "Predict the output before running."},
    {"prefer",       "/prɪˈfɜːr/",       "v.",      "更喜欢；偏爱",                   "Prefer static allocation on embedded."},
    {"prefix",       "/ˈpriː.fɪks/",     "n.",      "前缀",                           "Prefix search suggests matching words."},
    {"prepare",      "/prɪˈper/",        "v.",      "准备；预备",                     "Prepare thoroughly before exams."},
    {"present",      "/ˈprez.ənt/",      "adj./n./v.","当前的；礼物；呈现",           "Present results clearly and concisely."},
    {"preserve",     "/prɪˈzɜːrv/",      "v.",      "保留；保护；维持",               "Preserve indentation in ten-line OCR."},
    {"press",        "/pres/",           "v./n.",   "按；压；新闻界",                 "Press the pen tip onto the line."},
    {"pressure",     "/ˈpreʃ.ər/",       "n.",      "压强；压力",                     "Pressure equals force per unit area."},
    {"prevent",      "/prɪˈvent/",       "v.",      "防止；阻止",                     "Path checks prevent traversal bugs."},
    {"previous",     "/ˈpriː.vi.əs/",    "adj.",    "先前的；上一个的",               "Return to the previous card."},
    {"price",        "/praɪs/",          "n.",      "价格；代价",                     "Compare unit prices carefully."},
    {"primary",      "/ˈpraɪ.mer.i/",    "adj.",    "主要的；初级的；首要的",         "Identify the primary cause."},
    {"prime",        "/praɪm/",          "adj./n.", "质数的；素数；首要的",           "2, 3, 5, 7, 11 are prime numbers."},
    {"principle",    "/ˈprɪn.sə.pəl/",   "n.",      "原理；原则；定律",               "Reason from first principles."},
    {"print",        "/prɪnt/",          "v./n.",   "打印；印刷；输出",               "Printed text scans cleanly."},
    {"prior",        "/ˈpraɪ.ər/",       "adj.",    "先前的；优先的",                 "Build on prior knowledge."},
    {"priority",     "/praɪˈɔːr.ə.ti/",  "n.",      "优先级；重点",                   "Audio runs at higher priority."},
    {"private",      "/ˈpraɪ.vət/",      "adj.",    "私人的；私有的",                 "API keys stay in 0600 private config."},
    {"probability",  "/ˌprɑː.bəˈbɪl.ə.ti/","n.",    "概率；可能性",                   "Probability lies between 0 and 1."},
    {"probable",     "/ˈprɑː.bə.bəl/",   "adj.",    "很可能的",                       "Find the most probable value."},
    {"problem",      "/ˈprɑː.bləm/",     "n.",      "问题；习题",                     "Scan the math problem to solve."},
    {"procedure",    "/prəˈsiː.dʒər/",   "n.",      "步骤；程序；过程",               "Follow the lab procedure safely."},
    {"proceed",      "/proʊˈsiːd/",      "v.",      "继续进行；前进",                 "Proceed once all checks pass."},
    {"process",      "/ˈprɑː.ses/",      "n./v.",   "过程；进程；处理",               "Each app runs in its own process."},
    {"produce",      "/prəˈduːs/",       "v.",      "产生；生产；得出",               "Reactions produce new substances."},
    {"product",      "/ˈprɑː.dʌkt/",     "n.",      "乘积；产物；产品",               "The product of 6 and 7 is 42."},
    {"profile",      "/ˈproʊ.faɪl/",     "n.",      "简介；配置文件；轮廓",           "Profile memory before optimizing."},
    {"profit",       "/ˈprɑː.fɪt/",      "n./v.",   "利润；益处",                     "Profit equals revenue minus cost."},
    {"program",      "/ˈproʊ.ɡræm/",     "n./v.",   "程序；项目；编程",               "Write clean, portable programs."},
    {"progress",     "/ˈprɑː.ɡres/",     "n./v.",   "进步；进展",                     "Track reading progress per file."},
    {"project",      "/ˈprɑː.dʒekt/",    "n./v.",   "项目；工程；投影",               "Project the vector onto the x-axis."},
    {"promise",      "/ˈprɑː.mɪs/",      "n./v.",   "承诺；前景",                     "Keep promises with real tests."},
    {"promote",      "/prəˈmoʊt/",       "v.",      "促进；提升；推广",               "Good tools promote deep thinking."},
    {"prompt",       "/prɑːmpt/",        "n./adj./v.","提示词；迅速的；促使",         "Customize the AI system prompt."},
    {"pronounce",    "/prəˈnaʊns/",      "v.",      "发音；宣告",                     "Practice how to pronounce new words."},
    {"proof",        "/pruːf/",          "n.",      "证明；证据",                     "Write a rigorous geometric proof."},
    {"proper",       "/ˈprɑː.pər/",      "adj.",    "适当的；真（分数）",             "A proper fraction is less than 1."},
    {"property",     "/ˈprɑː.pər.ti/",   "n.",      "性质；属性；财产",               "Use the associative property."},
    {"proportion",   "/prəˈpɔːr.ʃən/",   "n.",      "比例；占比",                     "Direct proportion keeps y/x constant."},
    {"propose",      "/prəˈpoʊz/",       "v.",      "提议；提出",                     "Propose a clean experiment."},
    {"protect",      "/prəˈtekt/",       "v.",      "保护；防护",                     "Protect system apps from removal."},
    {"protein",      "/ˈproʊ.tiːn/",     "n.",      "蛋白质",                         "Enzymes are biological proteins."},
    {"proton",       "/ˈproʊ.tɑːn/",     "n.",      "质子",                           "Atomic number equals proton count."},
    {"prove",        "/pruːv/",          "v.",      "证明；证实",                     "Prove that triangle ABC is congruent."},
    {"provide",      "/prəˈvaɪd/",       "v.",      "提供；供给",                     "Provide clear error messages."},
    {"public",       "/ˈpʌb.lɪk/",       "adj./n.", "公共的；公开的",                 "Keep public headers minimal."},
    {"publish",      "/ˈpʌb.lɪʃ/",       "v.",      "发布；出版",                     "Publish open-source documentation."},
    {"pull",         "/pʊl/",            "v./n.",   "拉；下拉；拉力",                 "Pull down from the top edge."},
    {"pulse",        "/pʌls/",           "n.",      "脉冲；脉搏",                     "A short pulse triggers capture."},
    {"pure",         "/pjʊr/",           "adj.",    "纯粹的；纯的",                   "Pure C keeps the shell lightweight."},
    {"purpose",      "/ˈpɜːr.pəs/",      "n.",      "目的；用途",                     "Every tool serves a clear purpose."},
    {"push",         "/pʊʃ/",            "v./n.",   "推；推送；按压",                 "Push updated binaries via ADB."},
    {"put",          "/pʊt/",            "v.",      "放；放置；表达",                 "Put theory into practice."},
    {"quadratic",    "/kwɑːˈdræt.ɪk/",   "adj./n.", "二次的；二次方程",               "Solve quadratic equations via formula."},
    {"quality",      "/ˈkwɑː.lə.ti/",    "n.",      "质量；品质",                     "Prioritize quality over bloat."},
    {"quantity",     "/ˈkwɑːn.tə.ti/",   "n.",      "数量；物理量",                   "Check every scalar quantity."},
    {"quantum",      "/ˈkwɑːn.təm/",     "n.",      "量子",                           "Quantum mechanics describes atoms."},
    {"quarter",      "/ˈkwɔːr.tər/",     "n.",      "四分之一；一刻钟",               "A quarter of 360 is 90 degrees."},
    {"query",        "/ˈkwɪr.i/",        "n./v.",   "查询；询问",                     "Query the offline dictionary in 0ms."},
    {"question",     "/ˈkwes.tʃən/",     "n./v.",   "问题；题目；质疑",               "Scan the full question before solving."},
    {"quick",        "/kwɪk/",           "adj.",    "快的；迅速的",                   "Quick settings live in the top shade."},
    {"quiet",        "/ˈkwaɪ.ət/",       "adj.",    "安静的；轻声的",                 "Study best in a quiet room."},
    {"quit",         "/kwɪt/",           "v.",      "退出；放弃",                     "Quit cleanly without leaking memory."},
    {"quite",        "/kwaɪt/",          "adv.",    "相当；非常",                     "The layout looks quite crisp."},
    {"quote",        "/kwoʊt/",          "v./n.",   "引用；引号；名言",               "Quote exact text as evidence."},
    {"quotient",     "/ˈkwoʊ.ʃənt/",     "n.",      "商（除法结果）",                 "Find the quotient and remainder."},
    {"radian",       "/ˈreɪ.di.ən/",     "n.",      "弧度",                           "Pi radians equal 180 degrees."},
    {"radiation",    "/ˌreɪ.diˈeɪ.ʃən/", "n.",      "辐射",                           "Sunlight is electromagnetic radiation."},
    {"radical",      "/ˈræd.ɪ.kəl/",     "adj./n.", "根式的；根本的；自由基",         "Simplify the radical expression."},
    {"radio",        "/ˈreɪ.di.oʊ/",     "n.",      "无线电；收音机",                 "Radio waves carry Wi-Fi signals."},
    {"radius",       "/ˈreɪ.di.əs/",     "n.",      "半径",                           "Area of a circle is pi times radius^2."},
    {"raise",        "/reɪz/",           "v.",      "提高；举起；提出；乘方",         "Raise 2 to the 8th power."},
    {"random",       "/ˈræn.dəm/",       "adj.",    "随机的；任意的",                 "Shuffle flashcards in random order."},
    {"range",        "/reɪndʒ/",         "n./v.",   "值域；范围；幅度",               "The range of sin(x) is [-1, 1]."},
    {"rank",         "/ræŋk/",           "n./v.",   "等级；秩；排名",                 "Find the rank of the matrix."},
    {"rapid",        "/ˈræp.ɪd/",        "adj.",    "迅速的；快速的",                 "Rapid feedback accelerates mastery."},
    {"rare",         "/rer/",            "adj.",    "稀有的；罕见的",                 "Handle rare edge cases cleanly."},
    {"rate",         "/reɪt/",           "n./v.",   "速率；比率；评价",               "Reaction rate rises with heat."},
    {"rather",       "/ˈræð.ər/",        "adv.",    "相当；宁可；而是",               "Understand ideas rather than cram."},
    {"ratio",        "/ˈreɪ.ʃi.oʊ/",     "n.",      "比；比率；比例",                 "Golden ratio is about 1.618."},
    {"rational",     "/ˈræʃ.ən.əl/",     "adj.",    "有理的；理性的",                 "Every fraction p/q is rational."},
    {"raw",          "/rɔː/",            "adj.",    "原始的；未加工的",               "Raw grayscale frames come at 100fps."},
    {"ray",          "/reɪ/",            "n.",      "射线；光线",                     "Trace each light ray carefully."},
    {"reach",        "/riːtʃ/",          "v./n.",   "到达；达到",                     "Reach a solution step by step."},
    {"react",        "/riˈækt/",         "v.",      "反应；起化学反应",               "Acids react with bases to form salt."},
    {"reaction",     "/riˈæk.ʃən/",      "n.",      "反应；化学反应",                 "Balance the chemical reaction."},
    {"read",         "/riːd/",           "v.",      "阅读；读；读取",                 "Read the question twice carefully."},
    {"ready",        "/ˈred.i/",         "adj.",    "准备好的；就绪的",               "NPU OCR engine is ready."},
    {"real",         "/riːl/",           "adj.",    "真实的；实数的",                 "Does it have real roots?"},
    {"realize",      "/ˈriː.ə.laɪz/",    "v.",      "意识到；实现",                   "Realize where the bug came from."},
    {"really",       "/ˈriː.ə.li/",      "adv.",    "真正地；确实",                   "Really understand each definition."},
    {"reason",       "/ˈriː.zən/",       "n./v.",   "原因；理由；推理",               "Reason logically from premises."},
    {"recall",       "/rɪˈkɔːl/",        "v./n.",   "回忆；主动回忆",                 "Active recall strengthens memory."},
    {"receive",      "/rɪˈsiːv/",        "v.",      "接收；收到",                     "Receive SSE tokens in real time."},
    {"recent",       "/ˈriː.sənt/",      "adj.",    "最近的；近来的",                 "Open recent scans in one tap."},
    {"recognize",    "/ˈrek.əɡ.naɪz/",   "v.",      "识别；认出；承认",               "Recognize printed math formulas."},
    {"recommend",    "/ˌrek.əˈmend/",    "v.",      "推荐；建议",                     "Recommend reviewing weak cards."},
    {"record",       "/ˈrek.ərd/",       "n./v.",   "记录；录音；唱片",               "Record voice questions clearly."},
    {"recover",      "/rɪˈkʌv.ər/",      "v.",      "恢复；康复",                     "Recover gracefully from timeouts."},
    {"rectangle",    "/ˈrek.tæŋ.ɡəl/",   "n.",      "矩形；长方形",                   "Opposite sides of a rectangle are equal."},
    {"red",          "/red/",            "adj./n.", "红色的；红色",                   "Red indicator means recording."},
    {"reduce",       "/rɪˈduːs/",        "v.",      "减少；化简；还原",               "Reduce the equation to standard form."},
    {"refer",        "/rɪˈfɜːr/",        "v.",      "参考；提及；指代",               "What does 'it' refer to here?"},
    {"reference",    "/ˈref.ər.əns/",    "n.",      "参考；参照系；引用",             "Pick a convenient reference frame."},
    {"reflect",      "/rɪˈflekt/",       "v.",      "反射；反思；反映",               "Reflect on why a mistake happened."},
    {"reform",       "/rɪˈfɔːrm/",       "n./v.",   "改革；改进",                     "Continuous reform improves systems."},
    {"refresh",      "/rɪˈfreʃ/",        "v.",      "刷新；使恢复精力",               "Refresh the installed app list."},
    {"refuse",       "/rɪˈfjuːz/",       "v.",      "拒绝",                           "Refuse unsafe path traversal."},
    {"regard",       "/rɪˈɡɑːrd/",       "v./n.",   "看待；把……视为；问候",           "Regard errors as helpful signals."},
    {"region",       "/ˈriː.dʒən/",      "n.",      "区域；地区",                     "Shade the feasible region."},
    {"register",     "/ˈredʒ.ə.stər/",   "v./n.",   "注册；寄存器；登记",             "Register apps via app.json."},
    {"regular",      "/ˈreɡ.jə.lər/",    "adj.",    "规则的；定期的；正（多边形）",   "A regular pentagon has equal sides."},
    {"regulate",     "/ˈreɡ.jə.leɪt/",   "v.",      "调节；规范；控制",               "Feedback loops regulate temperature."},
    {"relate",       "/rɪˈleɪt/",        "v.",      "联系；相关；叙述",               "Relate force and acceleration."},
    {"relation",     "/rɪˈleɪ.ʃən/",     "n.",      "关系；联系",                     "Find the relation between x and y."},
    {"relative",     "/ˈrel.ə.tɪv/",     "adj./n.", "相对的；相关的；亲戚",           "Compute relative error in percent."},
    {"relax",        "/rɪˈlæks/",        "v.",      "放松；休息",                     "Relax your eyes during breaks."},
    {"release",      "/rɪˈliːs/",        "v./n.",   "释放；发布；松开",               "Release the Voice key to transcribe."},
    {"relevant",     "/ˈrel.ə.vənt/",    "adj.",    "相关的；切题的",                 "Focus on relevant given conditions."},
    {"reliable",     "/rɪˈlaɪ.ə.bəl/",   "adj.",    "可靠的；可信赖的",               "Offline features stay reliable."},
    {"rely",         "/rɪˈlaɪ/",         "v.",      "依赖；依靠",                     "Rely on verified unit tests."},
    {"remain",       "/rɪˈmeɪn/",        "v.",      "保持；剩余；留下",               "Total energy remains constant."},
    {"remainder",    "/rɪˈmeɪn.dər/",    "n.",      "余数；剩余部分",                 "17 divided by 5 leaves remainder 2."},
    {"remark",       "/rɪˈmɑːrk/",       "n./v.",   "评论；备注",                     "Add a brief remark to the note."},
    {"remember",     "/rɪˈmem.bər/",     "v.",      "记住；记得",                     "Reader remembers every book page."},
    {"remind",       "/rɪˈmaɪnd/",       "v.",      "提醒；使想起",                   "Timer sound reminds you to rest."},
    {"remote",       "/rɪˈmoʊt/",        "adj.",    "远程的；遥远的",                 "Call remote OpenAI endpoints securely."},
    {"remove",       "/rɪˈmuːv/",        "v.",      "移除；卸载；消除",               "Remove duplicate scanned lines."},
    {"render",       "/ˈren.dər/",       "v.",      "渲染；呈现；使成为",             "Render 640x172 previews headlessly."},
    {"renew",        "/rɪˈnuː/",         "v.",      "更新；续期；恢复",               "Renew focus after a short break."},
    {"repair",       "/rɪˈper/",         "v./n.",   "修理；修复",                     "Check filesystem with e2fsck."},
    {"repeat",       "/rɪˈpiːt/",        "v./n.",   "重复；复述",                     "Repeat tough flashcards until easy."},
    {"replace",      "/rɪˈpleɪs/",       "v.",      "替换；取代",                     "Replace x with 2 in the equation."},
    {"reply",        "/rɪˈplaɪ/",        "v./n.",   "回复；回答",                     "Stream AI reply token by token."},
    {"report",       "/rɪˈpɔːrt/",       "n./v.",   "报告；汇报",                     "a7-doctor outputs a health report."},
    {"represent",    "/ˌrep.rɪˈzent/",   "v.",      "代表；表示；象征",               "Let v represent final velocity."},
    {"request",      "/rɪˈkwest/",       "n./v.",   "请求；要求",                     "Cancel an active AI request anytime."},
    {"require",      "/rɪˈkwaɪər/",      "v.",      "需要；要求",                     "Proofs require clear justification."},
    {"research",     "/ˈriː.sɜːrtʃ/",    "n./v.",   "研究；调研",                     "Research precedes solid engineering."},
    {"reserve",      "/rɪˈzɜːrv/",       "v./n.",   "保留；预订；储备",               "Reserve RAM headroom on embedded."},
    {"reset",        "/ˌriːˈset/",       "v./n.",   "重置；复位",                     "Reset the stopwatch to zero."},
    {"resist",       "/rɪˈzɪst/",        "v.",      "抵抗；阻碍",                     "Inertia resists changes in motion."},
    {"resistance",   "/rɪˈzɪs.təns/",    "n.",      "电阻；阻力；抵抗",               "Resistance is measured in ohms."},
    {"resolve",      "/rɪˈzɑːlv/",       "v.",      "解决；分解；分辨",               "Resolve forces along x and y axes."},
    {"resource",     "/ˈriː.sɔːrs/",     "n.",      "资源；资料",                     "Respect single-core CPU resources."},
    {"respect",      "/rɪˈspekt/",       "n./v.",   "尊重；方面",                     "Differentiate with respect to x."},
    {"respond",      "/rɪˈspɑːnd/",      "v.",      "回应；响应",                     "Touch UI responds immediately."},
    {"response",     "/rɪˈspɑːns/",      "n.",      "响应；回复；回答",               "Parse streaming SSE responses."},
    {"responsible",  "/rɪˈspɑːn.sə.bəl/","adj.",    "负责的；有责任的",               "Each module has one responsibility."},
    {"rest",         "/rest/",           "n./v.",   "休息；静止；其余",               "An object starts from rest (v=0)."},
    {"restore",      "/rɪˈstɔːr/",       "v.",      "恢复；还原",                     "Restore backup if anything breaks."},
    {"restrict",     "/rɪˈstrɪkt/",      "v.",      "限制；约束",                     "Restrict x to positive values."},
    {"result",       "/rɪˈzʌlt/",        "n./v.",   "结果；导致",                     "Check if the result makes sense."},
    {"resume",       "/rɪˈzuːm/",        "v.",      "恢复；继续",                     "Resume reading from the saved page."},
    {"retain",       "/rɪˈteɪn/",        "v.",      "保留；记住",                     "Active practice helps retain words."},
    {"return",       "/rɪˈtɜːrn/",       "v./n.",   "返回；归还；回报",               "Return true when lookup succeeds."},
    {"reveal",       "/rɪˈviːl/",        "v.",      "揭示；显示",                     "Tap card to reveal the answer."},
    {"reverse",      "/rɪˈvɜːrs/",       "v./adj.", "反转；逆转；相反的",             "Check the reverse implication too."},
    {"review",       "/rɪˈvjuː/",        "v./n.",   "复习；回顾；审查",               "Review mistake cards every evening."},
    {"revise",       "/rɪˈvaɪz/",        "v.",      "修订；复习",                     "Revise notes before final tests."},
    {"revolution",   "/ˌrev.əˈluː.ʃən/", "n.",      "革命；公转；旋转",               "One full revolution is 360 degrees."},
    {"reward",       "/rɪˈwɔːrd/",       "n./v.",   "奖励；回报",                     "Consistency brings lasting rewards."},
    {"rhythm",       "/ˈrɪð.əm/",        "n.",      "节奏；韵律",                     "Find a steady study rhythm."},
    {"rich",         "/rɪtʃ/",           "adj.",    "丰富的；富有的",                 "Rich examples aid comprehension."},
    {"right",        "/raɪt/",           "adj./n.", "正确的；右边的；直（角）；权利", "A right triangle obeys a^2+b^2=c^2."},
    {"rigid",        "/ˈrɪdʒ.ɪd/",       "adj.",    "刚性的；严格的",                 "Rigid body dynamics studies rotation."},
    {"ring",         "/rɪŋ/",            "n./v.",   "环；铃声；响铃",                 "The Pomodoro timer rings softly."},
    {"rise",         "/raɪz/",           "v./n.",   "上升；增长；起立",               "Slope equals rise over run."},
    {"risk",         "/rɪsk/",           "n./v.",   "风险；冒险",                     "Avoid unnecessary flashing risks."},
    {"river",        "/ˈrɪv.ər/",        "n.",      "河流",                           "Civilizations grew near rivers."},
    {"road",         "/roʊd/",           "n.",      "道路；途径",                     "No royal road to geometry."},
    {"robot",        "/ˈroʊ.bɑːt/",      "n.",      "机器人",                         "Sensors guide autonomous robots."},
    {"rock",         "/rɑːk/",           "n.",      "岩石；摇滚",                     "Sedimentary rocks hold fossils."},
    {"role",         "/roʊl/",           "n.",      "角色；作用",                     "Each message has a system or user role."},
    {"roll",         "/roʊl/",           "v./n.",   "滚动；卷",                       "A sphere rolls down the ramp."},
    {"room",         "/ruːm/",           "n.",      "房间；空间；余地",               "Leave room for future apps."},
    {"root",         "/ruːt/",           "n.",      "根；平方根；根源",               "The square root of 81 is 9."},
    {"rotate",       "/ˈroʊ.teɪt/",      "v.",      "旋转；转动",                     "Rotate framebuffer 90 degrees."},
    {"rough",        "/rʌf/",            "adj.",    "粗糙的；粗略的",                 "A rough surface increases friction."},
    {"round",        "/raʊnd/",          "adj./v.", "圆形的；四舍五入；回合",         "Round 3.14159 to 3.14."},
    {"route",        "/ruːt/",           "n.",      "路线；路径",                     "Find the shortest route."},
    {"routine",      "/ruːˈtiːn/",       "n./adj.", "常规；日常习惯",                 "A calm routine lowers stress."},
    {"row",          "/roʊ/",            "n.",      "行；排",                         "Segment each text row cleanly."},
    {"rule",         "/ruːl/",           "n./v.",   "规则；法则；统治",               "Apply the product rule accurately."},
    {"run",          "/rʌn/",            "v./n.",   "运行；跑；运转",                 "Run host unit tests after edits."},
    {"rush",         "/rʌʃ/",            "v./n.",   "匆忙；冲",                       "Don't rush through word problems."},
    {"safe",         "/seɪf/",           "adj.",    "安全的；稳妥的",                 "Keep Slot A completely safe."},
    {"salt",         "/sɔːlt/",          "n.",      "盐；食盐",                       "Table salt is sodium chloride."},
    {"same",         "/seɪm/",           "adj.",    "相同的；同样的",                 "Both expressions yield the same value."},
    {"sample",       "/ˈsæm.pəl/",       "n./v.",   "样本；采样",                     "Audio records at 16000 samples/sec."},
    {"satisfy",      "/ˈsæt.ɪs.faɪ/",    "v.",      "满足；使满意",                   "Check if x = 4 satisfies the equation."},
    {"save",         "/seɪv/",           "v.",      "保存；节省；挽救",               "Save scanned questions with one tap."},
    {"say",          "/seɪ/",            "v.",      "说；表达",                       "Say the word aloud three times."},
    {"scale",        "/skeɪl/",          "n./v.",   "比例；规模；缩放；刻度",         "Downscale large PNGs before upload."},
    {"scan",         "/skæn/",           "v./n.",   "扫描；浏览",                     "Scan printed text or math formulas."},
    {"scene",        "/siːn/",           "n.",      "场景；现场；景象",               "Visualize the physics scene first."},
    {"schedule",     "/ˈskedʒ.uːl/",     "n./v.",   "日程；计划表；安排",             "Stick to a balanced study schedule."},
    {"scheme",       "/skiːm/",          "n.",      "方案；计划；配色方案",           "Use a clean dark color scheme."},
    {"scholar",      "/ˈskɑː.lər/",      "n.",      "学者；奖学金获得者",             "Great scholars stay humble."},
    {"school",       "/skuːl/",          "n.",      "学校；学派",                     "Bring the pen to school daily."},
    {"science",      "/ˈsaɪ.əns/",       "n.",      "科学；理科",                     "Science tests models against reality."},
    {"scope",        "/skoʊp/",          "n.",      "范围；作用域",                   "Keep each task tightly scoped."},
    {"score",        "/skɔːr/",          "n./v.",   "分数；得分",                     "Track quiz score improvements."},
    {"screen",       "/skriːn/",         "n./v.",   "屏幕；筛选",                     "Auto-sleep turns the screen off."},
    {"script",       "/skrɪpt/",         "n.",      "脚本；手稿",                     "Deploy updates with one script."},
    {"sea",          "/siː/",            "n.",      "海；海洋",                       "Sea level is the altitude baseline."},
    {"search",       "/sɜːrtʃ/",         "v./n.",   "搜索；查找",                     "Binary search finds words in O(log n)."},
    {"season",       "/ˈsiː.zən/",       "n.",      "季节；时期",                     "Earth's axial tilt creates seasons."},
    {"second",       "/ˈsek.ənd/",       "n./adj.", "秒；第二的",                     "Timer counts down every second."},
    {"secret",       "/ˈsiː.krət/",      "n./adj.", "秘密；机密的",                   "Never log secret API keys."},
    {"section",      "/ˈsek.ʃən/",       "n.",      "节；部分；截面",                 "Find the cross-section area."},
    {"sector",       "/ˈsek.tər/",       "n.",      "扇形；部门；扇区",               "Compute the area of a circle sector."},
    {"secure",       "/sɪˈkjʊr/",        "adj./v.", "安全的；稳固的；保护",           "Use HTTPS for secure API calls."},
    {"see",          "/siː/",            "v.",      "看见；明白；查阅",               "See docs/AI_SDK.md for details."},
    {"seed",         "/siːd/",           "n.",      "种子；随机种子",                 "Plants grow from tiny seeds."},
    {"seek",         "/siːk/",           "v.",      "寻找；寻求；定位",               "Seek understanding over memorization."},
    {"seem",         "/siːm/",           "v.",      "似乎；好像",                     "Hard proofs seem clear once mastered."},
    {"segment",      "/ˈseɡ.mənt/",      "n./v.",   "线段；分段；切分",               "Bisect line segment AB."},
    {"select",       "/sɪˈlekt/",        "v.",      "选择；挑选",                     "Select a tab on the left rail."},
    {"self",         "/self/",           "n.",      "自己；自我",                     "Self-testing builds real fluency."},
    {"sell",         "/sel/",            "v.",      "卖；销售",                       "Supply rises when prices rise."},
    {"send",         "/send/",           "v.",      "发送；寄",                       "Send the scan bundle to AI."},
    {"sense",        "/sens/",           "n./v.",   "感觉；意义；判断力",             "Check if the answer makes physical sense."},
    {"sensitive",    "/ˈsen.sə.tɪv/",    "adj.",    "敏感的；灵敏的",                 "Touch input is smooth and sensitive."},
    {"sentence",     "/ˈsen.təns/",      "n.",      "句子；判决",                     "Translate the full English sentence."},
    {"separate",     "/ˈsep.ər.ət/",     "adj./v.", "分开的；分离",                   "Separate core logic from UI."},
    {"sequence",     "/ˈsiː.kwəns/",     "n.",      "数列；序列；顺序",               "Find the nth term of the sequence."},
    {"series",       "/ˈsɪr.iːz/",       "n.",      "级数；系列；串联",               "Resistors in series add directly."},
    {"serious",      "/ˈsɪr.i.əs/",      "adj.",    "严肃的；严重的；认真的",         "Take unit testing seriously."},
    {"serve",        "/sɜːrv/",          "v.",      "服务；充当；供应",               "Good tools serve the learner."},
    {"service",      "/ˈsɜːr.vɪs/",      "n.",      "服务；系统服务",                 "S25timesync runs as a boot service."},
    {"session",      "/ˈseʃ.ən/",        "n.",      "会话；扫描会话；时段",           "Finish a 25-minute focus session."},
    {"set",          "/set/",            "n./v.",   "集合；设置；一套",               "Set brightness to a comfortable level."},
    {"settle",       "/ˈset.əl/",        "v.",      "解决；定居；稳定",               "Settle into deep focus mode."},
    {"several",      "/ˈsev.ər.əl/",     "det.",    "几个；若干",                     "Combine several lines into one note."},
    {"severe",       "/sɪˈvɪr/",         "adj.",    "严重的；严厉的",                 "Catch severe memory bugs early."},
    {"shade",        "/ʃeɪd/",           "n./v.",   "下拉栏；阴影；涂阴影",           "Pull down the top shade anywhere."},
    {"shadow",       "/ˈʃæd.oʊ/",        "n.",      "影子；阴影",                     "Avoid compiler variable shadowing."},
    {"shake",        "/ʃeɪk/",           "v./n.",   "摇动；抖动",                     "Hold steady without shaking."},
    {"shall",        "/ʃæl/",            "v.",      "将；应该",                       "We shall verify every single build."},
    {"shallow",      "/ˈʃæl.oʊ/",        "adj.",    "浅的；肤浅的",                   "Go beyond shallow memorization."},
    {"shape",        "/ʃeɪp/",           "n./v.",   "形状；图形；塑造",               "Identify the 2D geometric shape."},
    {"share",        "/ʃer/",            "v./n.",   "分享；共享；份额",               "All apps share liba7app UI widgets."},
    {"sharp",        "/ʃɑːrp/",          "adj.",    "锋利的；清晰的；急剧的",         "Sharp focus yields crisp OCR."},
    {"sheet",        "/ʃiːt/",           "n.",      "一张纸；表格；薄片",             "Keep a concise formula sheet."},
    {"shell",        "/ʃel/",            "n.",      "外壳；桌面壳；电子层",           "a7-shell is our pure-C desktop."},
    {"shift",        "/ʃɪft/",           "v./n.",   "移动；平移；切换",               "Horizontal shift moves f(x-h)."},
    {"shine",        "/ʃaɪn/",           "v.",      "发光；照耀",                     "Scan LED shines brightly on paper."},
    {"short",        "/ʃɔːrt/",          "adj.",    "短的；简短的；短路",             "Keep feedback concise and short."},
    {"should",       "/ʃʊd/",            "v.",      "应该；应当",                     "Apps should never crash the shell."},
    {"show",         "/ʃoʊ/",            "v./n.",   "展示；显示；证明",               "Show that LHS equals RHS."},
    {"shut",         "/ʃʌt/",            "v.",      "关闭；合上",                     "Shut down cleanly to protect flash."},
    {"side",         "/saɪd/",           "n.",      "边；侧面；一方",                 "Find the unknown side length."},
    {"sight",        "/saɪt/",           "n.",      "视力；视野；景象",               "Keep the end goal in sight."},
    {"sign",         "/saɪn/",           "n./v.",   "符号；正负号；迹象；签名",       "Check the sign of every term."},
    {"signal",       "/ˈsɪɡ.nəl/",       "n./v.",   "信号；发出信号",                 "Check Wi-Fi signal strength."},
    {"significant",  "/sɪɡˈnɪf.ə.kənt/", "adj.",    "显著的；有效的（数字）",         "Keep three significant figures."},
    {"silent",       "/ˈsaɪ.lənt/",      "adj.",    "安静的；无声的",                 "Mute audio in silent libraries."},
    {"silicon",      "/ˈsɪl.ɪ.kən/",     "n.",      "硅",                             "Modern chips are built on silicon."},
    {"similar",      "/ˈsɪm.ə.lər/",     "adj.",    "相似的；类似的",                 "Similar triangles have proportional sides."},
    {"simple",       "/ˈsɪm.pəl/",       "adj.",    "简单的；简朴的",                 "Keep simple things simple."},
    {"simplify",     "/ˈsɪm.plə.faɪ/",   "v.",      "化简；简化",                     "Simplify before plugging numbers in."},
    {"simulate",     "/ˈsɪm.jə.leɪt/",   "v.",      "模拟；仿真",                     "Simulate LVGL screens on host."},
    {"since",        "/sɪns/",           "conj./prep.","自从；既然；因为",            "Since x > 0, we can divide by x."},
    {"sine",         "/saɪn/",           "n.",      "正弦",                           "Sine of 30 degrees equals 0.5."},
    {"single",       "/ˈsɪŋ.ɡəl/",       "adj.",    "单一的；单个的",                 "RV1106G has a single ARM core."},
    {"sit",          "/sɪt/",            "v.",      "坐；位于",                       "Sit upright while reading."},
    {"site",         "/saɪt/",           "n.",      "地点；网站；位点",               "Verify official documentation sites."},
    {"situation",    "/ˌsɪtʃ.uˈeɪ.ʃən/", "n.",      "情况；处境；形势",               "Adapt your strategy to the situation."},
    {"size",         "/saɪz/",           "n.",      "大小；尺寸；字号",               "Adjust Reader font size easily."},
    {"sketch",       "/sketʃ/",          "n./v.",   "草图；简述；绘制",               "Sketch the parabola before solving."},
    {"skill",        "/skɪl/",           "n.",      "技能；技巧",                     "Problem solving is a trainable skill."},
    {"skip",         "/skɪp/",           "v.",      "跳过；忽略",                     "Skip already mastered flashcards."},
    {"sky",          "/skaɪ/",           "n.",      "天空",                           "Clear sky reveals bright stars."},
    {"sleep",        "/sliːp/",          "v./n.",   "睡眠；休眠；息屏",               "Configure auto-sleep timeout."},
    {"slice",        "/slaɪs/",          "n./v.",   "切片；切分",                     "Avoid slicing text rows in half."},
    {"slide",        "/slaɪd/",          "v./n.",   "滑动；幻灯片",                   "Slide the pen smoothly at steady speed."},
    {"slight",       "/slaɪt/",          "adj.",    "轻微的；略微的",                 "A slight tilt is handled cleanly."},
    {"slope",        "/sloʊp/",          "n.",      "斜率；斜坡",                     "Slope m equals (y2-y1)/(x2-x1)."},
    {"slot",         "/slɑːt/",          "n.",      "槽位；插槽",                     "A7-PenOS runs safely on Slot B."},
    {"slow",         "/sloʊ/",           "adj./v.", "慢的；放慢",                     "Slow down to avoid careless slips."},
    {"small",        "/smɔːl/",          "adj.",    "小的；少量的",                   "Small binaries boot in milliseconds."},
    {"smart",        "/smɑːrt/",         "adj.",    "智能的；聪明的",                 "Smart composition aligns figures."},
    {"smooth",       "/smuːð/",          "adj./v.", "平滑的；流畅的",                 "Smooth 60fps transitions feel great."},
    {"snap",         "/snæp/",           "v./n.",   "对齐；快照；折断",               "Snap sliders cleanly to values."},
    {"social",       "/ˈsoʊ.ʃəl/",       "adj.",    "社会的；社交的",                 "History examines social changes."},
    {"society",      "/səˈsaɪ.ə.ti/",    "n.",      "社会；社团",                     "Science transforms human society."},
    {"soft",         "/sɔːft/",          "adj.",    "柔和的；软的",                   "Soft sepia mode eases reading."},
    {"software",     "/ˈsɔːft.wer/",     "n.",      "软件",                           "Clean software lasts for years."},
    {"soil",         "/sɔɪl/",           "n.",      "土壤；泥土",                     "Roots absorb minerals from soil."},
    {"solar",        "/ˈsoʊ.lər/",       "adj.",    "太阳的；太阳能的",               "Solar panels convert light to power."},
    {"solid",        "/ˈsɑː.lɪd/",       "adj./n.", "固体的；扎实的；立体",           "Build a solid math foundation."},
    {"solution",     "/səˈluː.ʃən/",     "n.",      "解；溶液；解决方案",             "Verify the solution by plugging back."},
    {"solve",        "/sɑːlv/",          "v.",      "解；解决；解答",                 "Solve the system of equations."},
    {"some",         "/sʌm/",            "det.",    "一些；某些",                     "Some verbs have irregular past forms."},
    {"soon",         "/suːn/",           "adv.",    "不久；很快",                     "Results stream in very soon."},
    {"sort",         "/sɔːrt/",          "v./n.",   "排序；分类；种类",               "Sort files alphabetically."},
    {"sound",        "/saʊnd/",          "n./adj.", "声音；合理的；健全的",           "Sound travels at 340 m/s in air."},
    {"source",       "/sɔːrs/",          "n.",      "来源；源代码；电源",             "Read open-source C implementations."},
    {"south",        "/saʊθ/",           "n./adj.", "南方；南部的",                   "Birds migrate south in winter."},
    {"space",        "/speɪs/",          "n.",      "空间；空格；太空",               "Check free storage space."},
    {"span",         "/spæn/",           "n./v.",   "跨度；跨越",                     "Ten-line mode spans multiple rows."},
    {"speak",        "/spiːk/",          "v.",      "说话；讲",                       "Hold Voice key and speak clearly."},
    {"special",      "/ˈspeʃ.əl/",       "adj.",    "特殊的；专门的",                 "Check special right triangles."},
    {"species",      "/ˈspiː.ʃiːz/",     "n.",      "物种；种类",                     "Biodiversity protects many species."},
    {"specific",     "/spəˈsɪf.ɪk/",     "adj.",    "具体的；特定的；比（热）",       "Water has high specific heat."},
    {"specify",      "/ˈspes.ə.faɪ/",    "v.",      "指定；明确说明",                 "Specify units in every answer."},
    {"spectrum",     "/ˈspek.trəm/",     "n.",      "光谱；频谱",                     "A prism splits white light spectrum."},
    {"speech",       "/spiːtʃ/",         "n.",      "语音；演讲",                     "Convert speech to text with ASR."},
    {"speed",        "/spiːd/",          "n./v.",   "速度；速率",                     "Average speed is total d / total t."},
    {"spell",        "/spel/",           "v.",      "拼写",                           "Check how to spell irregular words."},
    {"spend",        "/spend/",          "v.",      "花费（时间/金钱）",              "Spend 15 minutes reviewing notes."},
    {"sphere",       "/sfɪr/",           "n.",      "球体；领域",                     "Volume of a sphere is 4/3 pi r^3."},
    {"spin",         "/spɪn/",           "v./n.",   "旋转；自旋",                     "Electrons carry intrinsic spin."},
    {"spirit",       "/ˈspɪr.ɪt/",       "n.",      "精神；心灵",                     "Keep a calm, persistent spirit."},
    {"split",        "/splɪt/",          "v./n.",   "拆分；分裂",                     "Split complex tasks into phases."},
    {"spot",         "/spɑːt/",          "n./v.",   "发现；地点；斑点",               "Spot layout bugs in screenshots."},
    {"spread",       "/spred/",          "v./n.",   "传播；展开；分布",               "Heat spreads through conduction."},
    {"spring",       "/sprɪŋ/",          "n.",      "弹簧；春天；泉",                 "Hooke's law: F = -kx for a spring."},
    {"square",       "/skwer/",          "n./adj./v.","正方形；平方；求平方",         "The square of 12 is 144."},
    {"stable",       "/ˈsteɪ.bəl/",      "adj.",    "稳定的；稳固的",                 "Keep system services rock-stable."},
    {"stack",        "/stæk/",           "n./v.",   "栈；堆叠",                       "Stack continuous text lines vertically."},
    {"stage",        "/steɪdʒ/",         "n.",      "阶段；舞台",                     "Verify each stage before moving on."},
    {"stand",        "/stænd/",          "v./n.",   "站立；代表；忍受",               "What does NPU stand for?"},
    {"standard",     "/ˈstæn.dərd/",     "n./adj.", "标准；标准的",                   "Use standard OpenAI API JSON."},
    {"star",         "/stɑːr/",          "n.",      "恒星；星星；星标",               "Star difficult words for review."},
    {"start",        "/stɑːrt/",         "v./n.",   "开始；启动",                     "Start a focused 25-minute timer."},
    {"state",        "/steɪt/",          "n./v.",   "状态；国家；陈述",               "State your assumptions clearly."},
    {"statement",    "/ˈsteɪt.mənt/",    "n.",      "陈述；命题；语句",               "Determine whether the statement holds."},
    {"static",       "/ˈstæt.ɪk/",       "adj.",    "静态的；静止的",                 "Static tables use zero heap RAM."},
    {"station",      "/ˈsteɪ.ʃən/",      "n.",      "站；车站；台",                   "Power stations generate electricity."},
    {"statistic",    "/stəˈtɪs.tɪk/",    "n.",      "统计量；统计学",                 "Statistics summarizes noisy data."},
    {"status",       "/ˈstæt.əs/",       "n.",      "状态；地位",                     "Check status badge in the top bar."},
    {"stay",         "/steɪ/",           "v.",      "保持；停留",                     "Stay curious and disciplined."},
    {"steady",       "/ˈsted.i/",        "adj.",    "稳定的；稳步的",                 "Move the pen at a steady pace."},
    {"step",         "/step/",           "n./v.",   "步骤；步；迈步",                 "Show every step of the solution."},
    {"still",        "/stɪl/",           "adv./adj.","仍然；静止的",                  "Offline dict still works without Wi-Fi."},
    {"stitch",       "/stɪtʃ/",          "v./n.",   "拼接；缝合",                     "Stitch 100fps frames into a strip."},
    {"stock",        "/stɑːk/",          "n./adj.", "原厂的；库存；股票",             "Keep Stock Slot A completely untouched."},
    {"stop",         "/stɑːp/",          "v./n.",   "停止；车站",                     "Tap Stop to cancel streaming AI."},
    {"storage",      "/ˈstɔːr.ɪdʒ/",     "n.",      "存储；储存空间",                 "Check /userdisk free storage."},
    {"store",        "/stɔːr/",          "v./n.",   "存储；商店",                     "Store notes in clean plain files."},
    {"story",        "/ˈstɔːr.i/",       "n.",      "故事；楼层",                     "Read a short story before sleep."},
    {"straight",     "/streɪt/",         "adj./adv.","直的；直接地",                  "A straight angle measures 180 degrees."},
    {"strange",      "/streɪndʒ/",       "adj.",    "奇怪的；陌生的",                 "Investigate strange logs right away."},
    {"strategy",     "/ˈstræt.ə.dʒi/",   "n.",      "策略；战略",                     "Pick the right study strategy."},
    {"stream",       "/striːm/",         "n./v.",   "流；流式传输；小溪",             "Stream AI answers via SSE."},
    {"strength",     "/streŋθ/",         "n.",      "力量；强度；优点",               "Check Wi-Fi signal strength."},
    {"stress",       "/stres/",          "n./v.",   "压力；应力；重音；强调",         "Mark word stress when learning."},
    {"strict",       "/strɪkt/",         "adj.",    "严格的；严密的",                 "Compile with strict -Wall -Wextra."},
    {"strike",       "/straɪk/",         "v./n.",   "击打；罢工；突然想到",           "A clever shortcut suddenly struck him."},
    {"string",       "/strɪŋ/",          "n.",      "字符串；细绳；弦",               "Always null-terminate C strings."},
    {"strip",        "/strɪp/",          "n./v.",   "长条；剥离（符号）",             "Strip debug symbols to shrink ELF."},
    {"stroke",       "/stroʊk/",         "n.",      "一笔；一次扫描；中风",           "Support up to 24 scan strokes."},
    {"strong",       "/strɔːŋ/",         "adj.",    "强的；坚固的",                   "Build strong fundamentals first."},
    {"structure",    "/ˈstrʌk.tʃər/",    "n./v.",   "结构；构造",                     "Analyze sentence structure first."},
    {"struggle",     "/ˈstrʌɡ.əl/",      "v./n.",   "努力；挣扎；奋斗",               "Struggle briefly before checking hints."},
    {"student",      "/ˈstuː.dənt/",     "n.",      "学生；学习者",                   "Built for curious students."},
    {"study",        "/ˈstʌd.i/",        "v./n.",   "学习；研究；书房",               "Open AI Study to scan questions."},
    {"style",        "/staɪl/",          "n.",      "风格；样式",                     "MIUIX dark style looks modern."},
    {"subject",      "/ˈsʌb.dʒekt/",     "n./adj.", "学科；主语；主题",               "Tag notes by subject: math/eng/phy."},
    {"submit",       "/səbˈmɪt/",        "v.",      "提交；服从",                     "Review answers before you submit."},
    {"substance",    "/ˈsʌb.stəns/",     "n.",      "物质；实质",                     "Pure substances have fixed melting points."},
    {"substitute",   "/ˈsʌb.stə.tuːt/",  "v./n.",   "代入；替代；替代品",             "Substitute u = x^2 to integrate."},
    {"subtract",     "/səbˈtrækt/",      "v.",      "减去；扣除",                     "Subtract 5 from both sides."},
    {"succeed",      "/səkˈsiːd/",       "v.",      "成功；继任",                     "Persistence helps you succeed."},
    {"success",      "/səkˈses/",        "n.",      "成功；成就",                     "Daily discipline leads to success."},
    {"such",         "/sʌtʃ/",           "det.",    "这样的；如此的",                 "Functions such as sin and cos."},
    {"sudden",       "/ˈsʌd.ən/",        "adj.",    "突然的；意外的",                 "Avoid sudden jumps in velocity."},
    {"suffer",       "/ˈsʌf.ər/",        "v.",      "遭受；忍受",                     "Don't suffer from tiny fonts."},
    {"sufficient",   "/səˈfɪʃ.ənt/",     "adj.",    "充分的；足够的",                 "Check sufficient conditions."},
    {"suggest",      "/səɡˈdʒest/",      "v.",      "建议；暗示；表明",               "Results suggest a linear trend."},
    {"suit",         "/suːt/",           "v./n.",   "适合；一套",                     "Pick a timer preset to suit you."},
    {"sum",          "/sʌm/",            "n./v.",   "和；总和；求和",                 "The sum of 1 to 100 is 5050."},
    {"summary",      "/ˈsʌm.ər.i/",      "n.",      "总结；摘要",                     "Ask AI for a 3-point summary."},
    {"sun",          "/sʌn/",            "n.",      "太阳；阳光",                     "The Sun is our nearest star."},
    {"super",        "/ˈsuː.pər/",       "adj.",    "超级的；极好的",                 "Super fast offline dictionary."},
    {"supply",       "/səˈplaɪ/",        "n./v.",   "供给；供应；电源",               "Check power supply voltage."},
    {"support",      "/səˈpɔːrt/",       "v./n.",   "支持；支撑",                     "Support both degree and radian."},
    {"suppose",      "/səˈpoʊz/",        "v.",      "假设；假定；认为",               "Suppose n is an even integer."},
    {"sure",         "/ʃʊr/",            "adj.",    "确信的；一定的",                 "Make sure the units cancel."},
    {"surface",      "/ˈsɜːr.fəs/",      "n.",      "表面；曲面",                     "Compute the surface area."},
    {"surprise",     "/sərˈpraɪz/",      "n./v.",   "惊奇；意外",                     "Unexpected results spark discovery."},
    {"surround",     "/səˈraʊnd/",       "v.",      "包围；环绕",                     "Air surrounds the entire globe."},
    {"survey",       "/ˈsɜːr.veɪ/",      "n./v.",   "调查；概览",                     "Survey the chapter headings first."},
    {"survive",      "/sərˈvaɪv/",       "v.",      "生存；幸存",                     "Adapted traits help species survive."},
    {"suspect",      "/səˈspekt/",       "v./n.",   "怀疑；推测",                     "Test any line you suspect."},
    {"suspend",      "/səˈspend/",       "v.",      "暂停；挂起；悬挂",               "Suspend idle polling to save power."},
    {"sustain",      "/səˈsteɪn/",       "v.",      "维持；持续；支撑",               "Sustain focus with Pomodoro breaks."},
    {"swap",         "/swɑːp/",          "v./n.",   "交换；交换空间",                 "RV1106G runs with 0 swap."},
    {"sweep",        "/swiːp/",          "v./n.",   "扫过；清扫",                     "Sweep the pen smoothly left to right."},
    {"swipe",        "/swaɪp/",          "v./n.",   "滑动（手势）",                   "Swipe down for quick controls."},
    {"switch",       "/swɪtʃ/",          "v./n.",   "开关；切换",                     "Switch between DEG and RAD."},
    {"symbol",       "/ˈsɪm.bəl/",       "n.",      "符号；象征",                     "Pi is a Greek math symbol."},
    {"symmetry",     "/ˈsɪm.ə.tri/",     "n.",      "对称；对称性",                   "Symmetry simplifies many integrals."},
    {"sync",         "/sɪŋk/",           "v./n.",   "同步",                           "Sync system time via Wi-Fi."},
    {"syntax",       "/ˈsɪn.tæks/",      "n.",      "语法；句法",                     "Check expression syntax first."},
    {"system",       "/ˈsɪs.təm/",       "n.",      "系统；体制；方程组",             "A7-PenOS is a complete Linux OS."},
    {"table",        "/ˈteɪ.bəl/",       "n.",      "表格；桌子；周期表",             "Consult the periodic table."},
    {"tag",          "/tæɡ/",            "n./v.",   "标签；标记",                     "Filter notes by subject tag."},
    {"take",         "/teɪk/",           "v.",      "拿；采取；花费（时间）",         "Take the derivative of both sides."},
    {"talk",         "/tɔːk/",           "v./n.",   "谈话；讨论",                     "Talk through proofs aloud."},
    {"tall",         "/tɔːl/",           "adj.",    "高的",                           "Measure how tall the tower is."},
    {"tangent",      "/ˈtæn.dʒənt/",     "n./adj.", "切线；正切；相切的",             "The tangent touches at one point."},
    {"tap",          "/tæp/",            "v./n.",   "轻点；点击",                     "Tap a card to flip the answer."},
    {"target",       "/ˈtɑːr.ɡət/",      "n./v.",   "目标；靶子",                     "Target 0 compiler warnings."},
    {"task",         "/tæsk/",           "n.",      "任务；作业",                     "Focus on one task per Pomodoro."},
    {"taste",        "/teɪst/",          "n./v.",   "味道；品味；品尝",               "Clean design shows good taste."},
    {"teach",        "/tiːtʃ/",          "v.",      "教；教授",                       "Teaching others deepens mastery."},
    {"team",         "/tiːm/",           "n.",      "团队；小组",                     "Good interfaces help teams work."},
    {"technique",    "/tekˈniːk/",       "n.",      "技术；技巧；方法",               "Master integration by parts technique."},
    {"technology",   "/tekˈnɑː.lə.dʒi/", "n.",      "技术；科技",                     "Technology amplifies learning."},
    {"tell",         "/tel/",            "v.",      "告诉；分辨",                     "Tell similar words apart."},
    {"temperature",  "/ˈtem.prə.tʃər/",  "n.",      "温度；采样温度",                 "Lower AI temperature for math."},
    {"template",     "/ˈtem.plət/",      "n.",      "模板；样板",                     "Create default ai.conf template."},
    {"temporary",    "/ˈtem.pə.rer.i/",  "adj.",    "临时的；暂时的",                 "Clean temporary files in /tmp."},
    {"tend",         "/tend/",           "v.",      "趋向；往往；照料",               "Values tend to a finite limit."},
    {"tense",        "/tens/",           "n./adj.", "时态；紧张的",                   "Check past vs present tense."},
    {"tension",      "/ˈten.ʃən/",       "n.",      "张力；拉力；紧张",               "Find the tension in the string."},
    {"term",         "/tɜːrm/",          "n.",      "项；术语；学期；条款",           "Combine like terms in algebra."},
    {"terminal",     "/ˈtɜːr.mə.nəl/",   "n./adj.", "终端；末端的",                   "Terminal velocity has zero net force."},
    {"test",         "/test/",           "n./v.",   "测试；测验；检验",               "Run unit tests on every change."},
    {"text",         "/tekst/",          "n.",      "文本；课文",                     "Extract clean UTF-8 text."},
    {"than",         "/ðæn/",            "conj.",   "比",                             "3.14 is greater than 3."},
    {"thank",        "/θæŋk/",           "v.",      "感谢",                           "Thank people who help you learn."},
    {"that",         "/ðæt/",            "det./pron.","那个；那",                     "Notice that both angles match."},
    {"theme",        "/θiːm/",           "n.",      "主题；配色主题",                 "Follow the MIUIX dark theme."},
    {"then",         "/ðen/",            "adv.",    "然后；那么；当时",               "Simplify first, then substitute."},
    {"theorem",      "/ˈθɪr.əm/",        "n.",      "定理",                           "Apply the Pythagorean theorem."},
    {"theory",       "/ˈθɪr.i/",         "n.",      "理论；学说",                     "Connect theory with real examples."},
    {"there",        "/ðer/",            "adv.",    "那里；存在",                     "There exists a unique root."},
    {"therefore",    "/ˈðer.fɔːr/",      "adv.",    "因此；所以",                     "Therefore, the triangle is right."},
    {"thermal",      "/ˈθɜːr.məl/",      "adj.",    "热的；热力的",                   "Thermal energy relates to motion."},
    {"thick",        "/θɪk/",            "adj.",    "厚的；粗的；浓的",               "Draw clear lines, not too thick."},
    {"thin",         "/θɪn/",            "adj.",    "薄的；细的",                     "A thin lens simplifies ray optics."},
    {"thing",        "/θɪŋ/",            "n.",      "事物；东西",                     "Do one thing well at a time."},
    {"think",        "/θɪŋk/",           "v.",      "思考；认为",                     "Think clearly before computing."},
    {"third",        "/θɜːrd/",          "adj./n.", "第三的；三分之一",               "Support third-party .a7pkg apps."},
    {"this",         "/ðɪs/",            "det./pron.","这个；这",                     "Save this card to Mistake Book."},
    {"thorough",     "/ˈθɜːr.oʊ/",       "adj.",    "彻底的；详尽的",                 "Perform a thorough code audit."},
    {"though",       "/ðoʊ/",            "conj.",   "虽然；尽管",                     "Compact though very capable."},
    {"thought",      "/θɔːt/",           "n.",      "想法；思考；思想",               "Organize your thoughts clearly."},
    {"thousand",     "/ˈθaʊ.zənd/",      "num.",    "千",                             "1000 milliseconds equal 1 second."},
    {"thread",       "/θred/",           "n.",      "线程；线索；线",                 "Capture runs in a worker thread."},
    {"three",        "/θriː/",           "num.",    "三",                             "Three non-collinear points define a plane."},
    {"threshold",    "/ˈθreʃ.hoʊld/",    "n.",      "阈值；门槛",                     "Tune adaptive binarize threshold."},
    {"through",      "/θruː/",           "prep.",   "穿过；通过；自始至终",           "Walk through the solution slowly."},
    {"throughout",   "/θruːˈaʊt/",       "prep.",   "贯穿；遍及",                     "Keep style consistent throughout."},
    {"throw",        "/θroʊ/",           "v.",      "投；抛；抛出",                   "A ball thrown upward slows at -g."},
    {"thumb",        "/θʌm/",            "n.",      "拇指；缩略图",                   "Tap the thumbnail to zoom in."},
    {"thus",         "/ðʌs/",            "adv.",    "因此；从而；如此",               "Thus, x = 5 is the only answer."},
    {"tick",         "/tɪk/",            "v./n.",   "滴答；勾选；时钟周期",           "Clock ticks smoothly every second."},
    {"tide",         "/taɪd/",           "n.",      "潮汐；潮流",                     "Lunar gravity pulls ocean tides."},
    {"tie",          "/taɪ/",            "v./n.",   "系；联系；平局",                 "Tie new words to example sentences."},
    {"tight",        "/taɪt/",           "adj.",    "紧的；紧凑的",                   "Tight 90 MiB RAM budget."},
    {"tilt",         "/tɪlt/",           "v./n.",   "倾斜；倾角",                     "Earth's 23.5 degree axial tilt."},
    {"time",         "/taɪm/",           "n./v.",   "时间；次数；计时",               "Sync system time automatically."},
    {"tiny",         "/ˈtaɪ.ni/",        "adj.",    "微小的；极小的",                 "a7-ctl binary is only 14 KB."},
    {"tip",          "/tɪp/",            "n.",      "笔尖；提示；小费",               "Press the pen tip gently to scan."},
    {"title",        "/ˈtaɪ.təl/",       "n.",      "标题；头衔",                     "Display the book title at top."},
    {"today",        "/təˈdeɪ/",         "n./adv.", "今天；当今",                     "Review ten new words today."},
    {"together",     "/təˈɡeð.ər/",      "adv.",    "一起；共同",                     "Stitch lines together seamlessly."},
    {"toggle",       "/ˈtɑː.ɡəl/",       "v./n.",   "切换；开关",                     "Toggle multi-line scan with one tap."},
    {"token",        "/ˈtoʊ.kən/",       "n.",      "词元；令牌；标记",               "Stream AI tokens as they arrive."},
    {"tomorrow",     "/təˈmɑːr.oʊ/",     "n./adv.", "明天",                           "Review today's notes tomorrow."},
    {"tone",         "/toʊn/",           "n.",      "音调；语气；色调",               "Play a gentle chime tone on done."},
    {"too",          "/tuː/",            "adv.",    "也；太",                         "Not too fast, not too slow."},
    {"tool",         "/tuːl/",           "n.",      "工具；手段",                     "CLI tools aid quick diagnostics."},
    {"tooth",        "/tuːθ/",           "n.",      "牙齿；齿",                       "Brush teeth twice a day."},
    {"top",          "/tɑːp/",           "n./adj.", "顶部；顶级的",                   "Pull from the top edge anywhere."},
    {"topic",        "/ˈtɑː.pɪk/",       "n.",      "主题；话题；专题",               "Group notes by study topic."},
    {"total",        "/ˈtoʊ.təl/",       "adj./n.", "总的；合计",                     "Check total token usage."},
    {"touch",        "/tʌtʃ/",           "v./n.",   "触摸；触控；接触",               "Touch targets stay >= 32 px."},
    {"tough",        "/tʌf/",            "adj.",    "棘手的；坚韧的",                 "Flag tough problems for review."},
    {"toward",       "/tɔːrd/",          "prep.",   "朝向；趋近",                     "Work steadily toward your goal."},
    {"tower",        "/ˈtaʊ.ər/",        "n.",      "塔；高楼",                       "Find the height of the tower."},
    {"town",         "/taʊn/",           "n.",      "城镇；市镇",                     "A quiet town near the hills."},
    {"trace",        "/treɪs/",          "v./n.",   "追踪；迹；痕迹",                 "Trace the reasoning step by step."},
    {"track",        "/træk/",           "v./n.",   "追踪；轨道；曲目",               "Track study time with Pomodoro."},
    {"trade",        "/treɪd/",          "n./v.",   "贸易；交易；权衡",               "Understand time-space trade-offs."},
    {"tradition",    "/trəˈdɪʃ.ən/",     "n.",      "传统；惯例",                     "Respect proven engineering traditions."},
    {"traffic",      "/ˈtræf.ɪk/",       "n.",      "交通；流量",                     "Compress PNGs to save Wi-Fi traffic."},
    {"train",        "/treɪn/",          "n./v.",   "火车；训练",                     "Train your intuition with examples."},
    {"trait",        "/treɪt/",          "n.",      "特征；性状",                     "Genes encode inherited traits."},
    {"transfer",     "/trænsˈfɜːr/",     "v./n.",   "转移；传递；传输",               "Heat transfer occurs in three ways."},
    {"transform",    "/trænsˈfɔːrm/",    "v.",      "变换；转化；改变",               "Transform degrees to radians."},
    {"transition",   "/trænˈzɪʃ.ən/",    "n.",      "过渡；跃迁；切换",               "Smooth transition between pages."},
    {"translate",    "/trænsˈleɪt/",     "v.",      "翻译；平移",                     "Translate English text accurately."},
    {"transmit",     "/trænsˈmɪt/",      "v.",      "传输；发射；传播",               "Transmit audio over WebSocket."},
    {"transparent",  "/trænsˈper.ənt/",  "adj.",    "透明的；清晰的",                 "Keep system status transparent."},
    {"transport",    "/ˈtræn.spɔːrt/",   "n./v.",   "运输；输运",                     "Active transport uses cell energy."},
    {"travel",       "/ˈtræv.əl/",       "v./n.",   "旅行；传播；行进",               "Light travels in straight lines."},
    {"treat",        "/triːt/",          "v./n.",   "对待；处理；治疗",               "Treat compiler warnings as errors."},
    {"tree",         "/triː/",           "n.",      "树；树状结构",                   "Parse expressions into a tree."},
    {"trend",        "/trend/",          "n.",      "趋势；倾向",                     "Observe the upward trend in data."},
    {"trial",        "/ˈtraɪ.əl/",       "n.",      "试验；尝试；审判",               "Run multiple independent trials."},
    {"triangle",     "/ˈtraɪ.æŋ.ɡəl/",   "n.",      "三角形",                         "Triangle angles sum to 180 degrees."},
    {"trick",        "/trɪk/",           "n.",      "技巧；窍门；花招",               "Notice the algebra trick here."},
    {"trigger",      "/ˈtrɪɡ.ər/",       "v./n.",   "触发；扳机",                     "Pen tip press triggers scan."},
    {"trim",         "/trɪm/",           "v./n.",   "裁剪；修剪",                     "Auto-trim dark scan borders."},
    {"trip",         "/trɪp/",           "n.",      "旅行；行程",                     "Round-trip test verifies encoding."},
    {"trouble",      "/ˈtrʌb.əl/",       "n.",      "麻烦；故障",                     "a7-doctor helps troubleshoot fast."},
    {"true",         "/truː/",           "adj.",    "真的；正确的；成立的",           "Check whether the identity is true."},
    {"trust",        "/trʌst/",          "v./n.",   "信任；信赖",                     "Verify rather than blindly trust."},
    {"truth",        "/truːθ/",          "n.",      "真理；真相",                     "Check truth tables for logic."},
    {"try",          "/traɪ/",           "v./n.",   "尝试；试一试",                   "Try solving it before viewing hints."},
    {"tube",         "/tuːb/",           "n.",      "管；试管",                       "Measure liquid volume in a tube."},
    {"tune",         "/tuːn/",           "v./n.",   "调优；调谐；曲调",               "Tune thresholds with real scans."},
    {"turn",         "/tɜːrn/",          "v./n.",   "转动；变成；轮次",               "Turn the screen off to save power."},
    {"twice",        "/twaɪs/",          "adv.",    "两次；两倍",                     "Read tricky questions twice."},
    {"two",          "/tuː/",            "num.",    "二；两个",                       "Two points determine a line."},
    {"type",         "/taɪp/",           "n./v.",   "类型；种类；打字",               "Type formulas with the soft keyboard."},
    {"typical",      "/ˈtɪp.ɪ.kəl/",     "adj.",    "典型的；代表性的",               "Study typical exam questions."},
    {"ultimate",     "/ˈʌl.tə.mət/",     "adj.",    "最终的；极限的",                 "Understanding is the ultimate goal."},
    {"unable",       "/ʌnˈeɪ.bəl/",      "adj.",    "不能的；无法的",                 "Show clear notice if unable to connect."},
    {"uncertain",    "/ʌnˈsɜːr.tən/",    "adj.",    "不确定的",                       "Mark uncertain cards for review."},
    {"under",        "/ˈʌn.dər/",        "prep.",   "在……下面；在……条件下",         "Area under a curve is its integral."},
    {"undergo",      "/ˌʌn.dərˈɡoʊ/",    "v.",      "经历；经受",                     "Gas undergoes thermal expansion."},
    {"underline",    "/ˌʌn.dərˈlaɪn/",   "v.",      "画下划线；强调",                 "Underline key words in the stem."},
    {"understand",   "/ˌʌn.dərˈstænd/",  "v.",      "理解；明白",                     "Truly understand why a rule works."},
    {"undo",         "/ʌnˈduː/",         "v.",      "撤销；取消",                     "Undo the last unwanted stroke."},
    {"uniform",      "/ˈjuː.nə.fɔːrm/",  "adj./n.", "均匀的；匀速的；制服",           "Uniform circular motion."},
    {"union",        "/ˈjuːn.jən/",      "n.",      "并集；联合；联盟",               "Find the union of sets A and B."},
    {"unique",       "/juˈniːk/",        "adj.",    "唯一的；独特的",                 "Every note gets a unique ID."},
    {"unit",         "/ˈjuː.nɪt/",       "n.",      "单位；单元；单元测试",           "Always include physical units."},
    {"unite",        "/juˈnaɪt/",        "v.",      "联合；统一",                     "Unite offline speed with cloud AI."},
    {"universal",    "/ˌjuː.nəˈvɜːr.səl/","adj.",   "通用的；普遍的；万有的",         "Universal pull-down menu everywhere."},
    {"universe",     "/ˈjuː.nə.vɜːrs/",  "n.",      "宇宙；全域",                     "Physics studies the entire universe."},
    {"unknown",      "/ʌnˈnoʊn/",        "adj./n.", "未知的；未知数",                 "Solve for the unknown variable x."},
    {"unless",       "/ənˈles/",         "conj.",   "除非；如果不",                   "Skip sleep unless idle timeout hits."},
    {"unlike",       "/ʌnˈlaɪk/",        "prep.",   "不像；与……不同",                 "Unlike RAM, flash persists on reboot."},
    {"unlock",       "/ʌnˈlɑːk/",        "v.",      "解锁；开启",                     "Press Power key to unlock screen."},
    {"until",        "/ənˈtɪl/",         "conj./prep.","直到……为止",                  "Loop until all strokes finish."},
    {"unusual",      "/ʌnˈjuː.ʒu.əl/",   "adj.",    "不寻常的；罕见的",               "Log unusual hardware states."},
    {"up",           "/ʌp/",             "adv./prep.","向上；完成",                   "Look up any scanned English word."},
    {"update",       "/ʌpˈdeɪt/",        "v./n.",   "更新；升级",                     "Update the OS with one script."},
    {"upgrade",      "/ˈʌp.ɡreɪd/",      "v./n.",   "升级；提升",                     "Upgrade A7-PenOS to v2.0."},
    {"upload",       "/ʌpˈloʊd/",        "v./n.",   "上传",                           "Compress PNG before AI upload."},
    {"upon",         "/əˈpɑːn/",         "prep.",   "在……之上；一……就",               "Build upon solid foundations."},
    {"upper",        "/ˈʌp.ər/",         "adj.",    "上面的；上限的",                 "Check upper and lower bounds."},
    {"urban",        "/ˈɜːr.bən/",       "adj.",    "城市的；都市的",                 "Urban geography studies cities."},
    {"urge",         "/ɜːrdʒ/",          "v./n.",   "敦促；强烈愿望",                 "Resist the urge to skip tests."},
    {"usage",        "/ˈjuː.sɪdʒ/",      "n.",      "用法；使用量",                   "Monitor CPU, NPU, and RAM usage."},
    {"use",          "/juːz/",           "v./n.",   "使用；用途",                     "Use pure C for low RAM."},
    {"useful",       "/ˈjuːs.fəl/",      "adj.",    "有用的；实用的",                 "Keep error hints truly useful."},
    {"user",         "/ˈjuː.zər/",       "n.",      "用户；使用者",                   "Store user books in /userdisk."},
    {"usual",        "/ˈjuː.ʒu.əl/",     "adj.",    "通常的；惯常的",                 "Follow the usual order of operations."},
    {"utility",      "/juːˈtɪl.ə.ti/",   "n.",      "实用工具；效用",                 "a7-doctor is a handy CLI utility."},
    {"vacuum",       "/ˈvæk.juːm/",      "n.",      "真空",                           "Light moves fastest in a vacuum."},
    {"valid",        "/ˈvæl.ɪd/",        "adj.",    "有效的；合法的；成立的",         "Check that the input is valid."},
    {"valley",       "/ˈvæl.i/",         "n.",      "山谷；波谷",                     "Local minimum sits at a valley."},
    {"value",        "/ˈvæl.juː/",       "n./v.",   "值；数值；价值",                 "Compute the exact numerical value."},
    {"vapor",        "/ˈveɪ.pər/",       "n.",      "蒸汽；水汽",                     "Water boils into invisible vapor."},
    {"variable",     "/ˈver.i.ə.bəl/",   "n./adj.", "变量；可变的",                   "Isolate the target variable."},
    {"variety",      "/vəˈraɪ.ə.ti/",    "n.",      "多样性；种类",                   "Practice a variety of questions."},
    {"various",      "/ˈver.i.əs/",      "adj.",    "各种各样的",                     "Works with various OpenAI providers."},
    {"vary",         "/ˈver.i/",         "v.",      "变化；不同",                     "Results vary with temperature."},
    {"vast",         "/væst/",           "adj.",    "广阔的；巨大的",                 "21 GB /userdisk holds vast books."},
    {"vector",       "/ˈvek.tər/",       "n.",      "向量；矢量",                     "Add vectors head-to-tail."},
    {"velocity",     "/vəˈlɑː.sə.ti/",   "n.",      "速度（矢量）",                   "Velocity includes direction."},
    {"verb",         "/vɜːrb/",          "n.",      "动词",                           "Match subject and verb tense."},
    {"verify",       "/ˈver.ə.faɪ/",     "v.",      "验证；核实",                     "Verify every build before commit."},
    {"version",      "/ˈvɜːr.ʒən/",      "n.",      "版本",                           "A7-PenOS v2.0.0."},
    {"vertical",     "/ˈvɜːr.tɪ.kəl/",   "adj.",    "垂直的；竖直的",                 "Vertical lines have undefined slope."},
    {"very",         "/ˈver.i/",         "adv.",    "非常；很",                       "Offline lookup is very fast."},
    {"via",          "/ˈvaɪ.ə/",         "prep.",   "通过；经由",                     "Sync clock via Wi-Fi NTP."},
    {"vibrate",      "/ˈvaɪ.breɪt/",     "v.",      "振动；颤动",                     "Sound comes from vibrating objects."},
    {"victory",      "/ˈvɪk.tər.i/",     "n.",      "胜利",                           "Small daily wins build victory."},
    {"video",        "/ˈvɪd.i.oʊ/",      "n.",      "视频",                           "BiliPen plays videos smoothly."},
    {"view",         "/vjuː/",           "n./v.",   "视图；观点；查看",               "View stitched images fullscreen."},
    {"virtual",      "/ˈvɜːr.tʃu.əl/",   "adj.",    "虚拟的；虚（像）",               "Flat mirrors produce virtual images."},
    {"virus",        "/ˈvaɪ.rəs/",       "n.",      "病毒",                           "Viruses need host cells to replicate."},
    {"visible",      "/ˈvɪz.ə.bəl/",     "adj.",    "可见的；明显的",                 "Visible light spans 380 to 700 nm."},
    {"vision",       "/ˈvɪʒ.ən/",        "n.",      "视觉；视力；多模态视觉",         "Vision models read scanned diagrams."},
    {"visit",        "/ˈvɪz.ɪt/",        "v./n.",   "访问；参观",                     "Revisit starred cards weekly."},
    {"visual",       "/ˈvɪʒ.u.əl/",      "adj.",    "视觉的；直观的",                 "Visual checks catch UI clipping."},
    {"vital",        "/ˈvaɪ.təl/",       "adj.",    "至关重要的；生命的",             "Sleep is vital for memory."},
    {"vocabulary",   "/voʊˈkæb.jə.ler.i/","n.",     "词汇；词汇量",                   "Grow vocabulary through reading."},
    {"voice",        "/vɔɪs/",           "n.",      "声音；语音；语态",               "Press Voice key to ask aloud."},
    {"void",         "/vɔɪd/",           "adj./n.", "空的；无效的；无返回值",         "A void function returns nothing."},
    {"voltage",      "/ˈvoʊl.tɪdʒ/",     "n.",      "电压",                           "V = I * R links voltage and current."},
    {"volume",       "/ˈvɑːl.juːm/",     "n.",      "体积；音量；卷",                 "Adjust speaker volume in the shade."},
    {"vote",         "/voʊt/",           "v./n.",   "投票；表决",                     "Democracy relies on fair votes."},
    {"wait",         "/weɪt/",           "v./n.",   "等待；等候",                     "Wait for Wi-Fi before syncing time."},
    {"wake",         "/weɪk/",           "v.",      "唤醒；醒来",                     "Press Power key to wake screen."},
    {"walk",         "/wɔːk/",           "v./n.",   "步行；走",                       "Take a short walk to clear your mind."},
    {"wall",         "/wɔːl/",           "n.",      "墙；壁",                         "Cell walls support plant stems."},
    {"want",         "/wɑːnt/",          "v.",      "想要；需要",                     "Decide what you want to master."},
    {"warm",         "/wɔːrm/",          "adj./v.", "温暖的；热身",                   "Warm sepia color eases night reading."},
    {"warn",         "/wɔːrn/",          "v.",      "警告；提醒",                     "Warn user when battery < 10%."},
    {"wash",         "/wɑːʃ/",           "v.",      "洗；冲洗",                       "Keep hands clean before touching optics."},
    {"waste",        "/weɪst/",          "v./n.",   "浪费；废物",                     "Don't waste RAM on idle buffers."},
    {"watch",        "/wɑːtʃ/",          "v./n.",   "观看；注意；手表",               "Watch out for division by zero."},
    {"water",        "/ˈwɔː.tər/",       "n.",      "水",                             "Water freezes at 0 degrees Celsius."},
    {"watt",         "/wɑːt/",           "n.",      "瓦特（功率单位）",               "One watt equals one joule per second."},
    {"wave",         "/weɪv/",           "n./v.",   "波；波浪；挥手",                 "Wave speed equals frequency times lambda."},
    {"way",          "/weɪ/",            "n.",      "方法；道路；方式",               "There is often more than one way."},
    {"weak",         "/wiːk/",           "adj.",    "弱的；薄弱的",                   "Review weak topics first."},
    {"wealth",       "/welθ/",           "n.",      "财富；丰富",                     "Knowledge is lasting wealth."},
    {"wear",         "/wer/",            "v.",      "穿；戴；磨损",                   "Limit flash writes to avoid wear."},
    {"weather",      "/ˈweð.ər/",        "n.",      "天气；气象",                     "Weather changes day by day."},
    {"web",          "/web/",            "n.",      "网络；网页；网",                 "REST APIs work over the web."},
    {"week",         "/wiːk/",           "n.",      "周；星期",                       "Review all mistakes every week."},
    {"weigh",        "/weɪ/",            "v.",      "称重；权衡",                     "Weigh pros and cons carefully."},
    {"weight",       "/weɪt/",           "n.",      "重量；权重",                     "Weight equals mass times gravity."},
    {"welcome",      "/ˈwel.kəm/",       "v./adj.", "欢迎；受欢迎的",                 "Welcome to A7-PenOS v2.0."},
    {"well",         "/wel/",            "adv./adj.","好地；充分地；健康的",          "Well-tested code sleeps soundly."},
    {"west",         "/west/",           "n./adj.", "西方；西部的",                   "The sun sets in the west."},
    {"wet",          "/wet/",            "adj.",    "湿的；潮湿的",                   "Keep electronics away from wet paper."},
    {"what",         "/wʌt/",            "pron.",   "什么",                           "Clarify what the question asks."},
    {"wheel",        "/wiːl/",           "n.",      "轮子；车轮",                     "Don't reinvent the wheel needlessly."},
    {"when",         "/wen/",            "adv./conj.","什么时候；当……时",             "Sync time when Wi-Fi connects."},
    {"where",        "/wer/",            "adv.",    "在哪里",                         "Check where the curve crosses zero."},
    {"whether",      "/ˈweð.ər/",        "conj.",   "是否",                           "Check whether the root is valid."},
    {"which",        "/wɪtʃ/",           "pron.",   "哪一个",                         "Which formula fits best here?"},
    {"while",        "/waɪl/",           "conj./n.","当……时；然而；一会儿",           "Stream tokens while you read."},
    {"white",        "/waɪt/",           "adj./n.", "白色的；白色",                   "White paper reflects LED light."},
    {"who",          "/huː/",            "pron.",   "谁",                             "Who discovered calculus?"},
    {"whole",        "/hoʊl/",           "adj./n.", "整个的；全部",                   "Read the whole paragraph first."},
    {"why",          "/waɪ/",            "adv.",    "为什么",                         "Always ask why a theorem is true."},
    {"wide",         "/waɪd/",           "adj.",    "宽的；广泛的",                   "640px wide landscape display."},
    {"width",        "/wɪdθ/",           "n.",      "宽度",                           "Area equals width times height."},
    {"wild",         "/waɪld/",          "adj.",    "野生的；狂野的",                 "Protect wild ecosystems."},
    {"will",         "/wɪl/",            "v./n.",   "将要；意志；意愿",               "Consistent effort will pay off."},
    {"win",          "/wɪn/",            "v./n.",   "赢得；获胜",                     "Every mastered card is a win."},
    {"wind",         "/wɪnd/",           "n.",      "风；气流",                       "Wind turbines capture air energy."},
    {"window",       "/ˈwɪn.doʊ/",       "n.",      "窗口；窗户",                     "Multi-line scan has a 10s window."},
    {"wing",         "/wɪŋ/",            "n.",      "翅膀；机翼",                     "Airflow over a wing creates lift."},
    {"winter",       "/ˈwɪn.tər/",       "n.",      "冬天；冬季",                     "Batteries drain faster in winter."},
    {"wire",         "/waɪər/",          "n.",      "电线；导线",                     "Copper wire has low resistance."},
    {"wise",         "/waɪz/",           "adj.",    "明智的；聪明的",                 "A wise learner reviews mistakes."},
    {"wish",         "/wɪʃ/",            "v./n.",   "希望；祝愿",                     "Wish you smooth exams!"},
    {"with",         "/wɪð/",            "prep.",   "和；用；带有",                   "Compile with -Wall -Wextra."},
    {"within",       "/wɪðˈɪn/",         "prep.",   "在……之内",                       "Keep RAM within 90 MiB."},
    {"without",      "/wɪðˈaʊt/",        "prep.",   "没有；不用",                     "Works offline without Wi-Fi."},
    {"witness",      "/ˈwɪt.nəs/",       "n./v.",   "目击；见证",                     "Witness the power of small C code."},
    {"woman",        "/ˈwʊm.ən/",        "n.",      "女人；女性",                     "Marie Curie was a pioneering woman."},
    {"wonder",       "/ˈwʌn.dər/",       "v./n.",   "想知道；惊叹；奇迹",             "Wonder leads to scientific inquiry."},
    {"wood",         "/wʊd/",            "n.",      "木头；树林",                     "Wood is a thermal insulator."},
    {"word",         "/wɜːrd/",          "n.",      "单词；词语；话语",               "Scan any English word for instant lookup."},
    {"work",         "/wɜːrk/",          "v./n.",   "工作；做功；作品；起作用",       "Work equals force times distance."},
    {"world",        "/wɜːrld/",         "n.",      "世界；领域",                     "Explore the world through books."},
    {"worry",        "/ˈwɜːr.i/",        "v./n.",   "担心；忧虑",                     "Prepare well and worry less."},
    {"worth",        "/wɜːrθ/",          "adj./n.", "值得的；价值",                   "Good habits are worth every effort."},
    {"would",        "/wʊd/",            "v.",      "将会；愿意",                     "What would happen if mass doubled?"},
    {"wrap",         "/ræp/",            "v.",      "换行；包裹",                     "Wrap long lines cleanly on screen."},
    {"write",        "/raɪt/",           "v.",      "写；编写；写入",                 "Write clean, modular C code."},
    {"wrong",        "/rɔːŋ/",           "adj.",    "错误的；不对的",                 "Save wrong answers to Mistake Book."},
    {"year",         "/jɪr/",            "n.",      "年；年度",                       "One year has 365.25 days."},
    {"yellow",       "/ˈjel.oʊ/",        "adj./n.", "黄色的；黄色",                   "Yellow badge marks pending scan."},
    {"yes",          "/jes/",            "adv.",    "是；对",                         "Yes, offline lookup works instantly."},
    {"yesterday",    "/ˈjes.tər.deɪ/",   "n./adv.", "昨天",                           "Review words scanned yesterday."},
    {"yet",          "/jet/",            "adv./conj.","还；然而；至今",               "Don't know it yet? Keep practicing."},
    {"yield",        "/jiːld/",          "v./n.",   "产生；屈服；产率",               "This substitution yields a clean integral."},
    {"young",        "/jʌŋ/",            "adj.",    "年轻的；幼小的",                 "Young minds absorb ideas rapidly."},
    {"zero",         "/ˈzɪr.oʊ/",        "num./n.", "零；零点",                       "Find all zeros of the polynomial."},
    {"zone",         "/zoʊn/",           "n.",      "区域；地带；时区",               "Set local time zone to Asia/Shanghai."},
    {"zoom",         "/zuːm/",           "v./n.",   "缩放；放大",                     "Tap thumbnail to zoom the image."},
};

static const size_t k_builtin_count = sizeof(k_builtin_dict) / sizeof(k_builtin_dict[0]);

/* Common English irregular verbs, plurals, and comparatives */
static const dict_irreg_t k_irregulars[] = {
    {"am",         "be"},
    {"are",        "be"},
    {"is",         "be"},
    {"was",        "be"},
    {"were",       "be"},
    {"been",       "be"},
    {"being",      "be"},
    {"had",        "have"},
    {"has",        "have"},
    {"did",        "do"},
    {"does",       "do"},
    {"done",       "do"},
    {"went",       "go"},
    {"gone",       "go"},
    {"goes",       "go"},
    {"came",       "come"},
    {"became",     "become"},
    {"began",      "begin"},
    {"begun",      "begin"},
    {"broke",      "break"},
    {"broken",     "break"},
    {"brought",    "bring"},
    {"built",      "build"},
    {"bought",     "buy"},
    {"caught",     "catch"},
    {"chose",      "choose"},
    {"chosen",     "choose"},
    {"dealt",      "deal"},
    {"drew",       "draw"},
    {"drawn",      "draw"},
    {"drove",      "drive"},
    {"driven",     "drive"},
    {"ate",        "eat"},
    {"eaten",      "eat"},
    {"fell",       "fall"},
    {"fallen",     "fall"},
    {"felt",       "feel"},
    {"found",      "find"},
    {"forgot",     "forget"},
    {"forgotten",  "forget"},
    {"got",        "get"},
    {"gotten",     "get"},
    {"gave",       "give"},
    {"given",      "give"},
    {"grew",       "grow"},
    {"grown",      "grow"},
    {"heard",      "hear"},
    {"held",       "hold"},
    {"kept",       "keep"},
    {"knew",       "know"},
    {"known",      "know"},
    {"led",        "lead"},
    {"left",       "leave"},
    {"lost",       "lose"},
    {"made",       "make"},
    {"meant",      "mean"},
    {"met",        "meet"},
    {"paid",       "pay"},
    {"ran",        "run"},
    {"said",       "say"},
    {"saw",        "see"},
    {"seen",       "see"},
    {"sold",       "sell"},
    {"sent",       "send"},
    {"sat",        "sit"},
    {"slept",      "sleep"},
    {"spoke",      "speak"},
    {"spoken",     "speak"},
    {"spent",      "spend"},
    {"stood",      "stand"},
    {"struck",     "strike"},
    {"took",       "take"},
    {"taken",      "take"},
    {"taught",     "teach"},
    {"told",       "tell"},
    {"thought",    "think"},
    {"threw",      "throw"},
    {"thrown",     "throw"},
    {"understood", "understand"},
    {"woke",       "wake"},
    {"woken",      "wake"},
    {"wore",       "wear"},
    {"worn",       "wear"},
    {"won",        "win"},
    {"wrote",      "write"},
    {"written",    "write"},
    {"arose",      "arise"},
    {"arisen",     "arise"},
    {"bore",       "bear"},
    {"borne",      "bear"},
    {"children",   "child"},
    {"men",        "man"},
    {"women",      "woman"},
    {"feet",       "foot"},
    {"teeth",      "tooth"},
    {"mice",       "mouse"},
    {"axes",       "axis"},
    {"bases",      "basis"},
    {"analyses",   "analysis"},
    {"crises",     "crisis"},
    {"indices",    "index"},
    {"matrices",   "matrix"},
    {"nuclei",     "nucleus"},
    {"phenomena",  "phenomenon"},
    {"radii",      "radius"},
    {"hypotheses", "hypothesis"},
    {"better",     "good"},
    {"best",       "good"},
    {"worse",      "bad"},
    {"worst",      "bad"},
    {"further",    "far"},
    {"farther",    "far"},
    {"fewer",      "few"},
    {"fewest",     "few"},
};

static const size_t k_irregular_count = sizeof(k_irregulars) / sizeof(k_irregulars[0]);

/* Optional user-loaded custom dictionary */
static a7_dict_entry_t *g_custom = NULL;
static size_t           g_custom_count = 0;

static void fill_from_static(const dict_static_t *s, a7_dict_entry_t *out) {
    memset(out, 0, sizeof(*out));
    copy_str(out->word, sizeof(out->word), s->word);
    copy_str(out->phonetic, sizeof(out->phonetic), s->phonetic);
    copy_str(out->pos, sizeof(out->pos), s->pos);
    copy_str(out->meaning, sizeof(out->meaning), s->meaning);
    copy_str(out->example, sizeof(out->example), s->example);
    out->from_custom = false;
}

static bool lookup_exact_custom(const char *w, a7_dict_entry_t *out) {
    if (!g_custom || g_custom_count == 0) return false;
    for (size_t i = 0; i < g_custom_count; i++) {
        if (strcmp(g_custom[i].word, w) == 0) {
            if (out) *out = g_custom[i];
            return true;
        }
    }
    return false;
}

static bool lookup_exact_builtin(const char *w, a7_dict_entry_t *out) {
    size_t lo = 0;
    size_t hi = k_builtin_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int cmp = strcmp(k_builtin_dict[mid].word, w);
        if (cmp == 0) {
            if (out) fill_from_static(&k_builtin_dict[mid], out);
            return true;
        } else if (cmp < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return false;
}

static bool lookup_exact(const char *w, a7_dict_entry_t *out) {
    if (!w || !w[0]) return false;
    if (lookup_exact_custom(w, out)) return true;
    return lookup_exact_builtin(w, out);
}

static bool try_candidate(const char *cand,
                          a7_dict_entry_t *out,
                          char *matched_stem,
                          size_t stem_sz) {
    if (!cand || strlen(cand) < 2) return false;
    if (lookup_exact(cand, out)) {
        if (matched_stem && stem_sz > 0) copy_str(matched_stem, stem_sz, cand);
        return true;
    }
    return false;
}

static bool ends_with(const char *s, size_t len, const char *suf) {
    size_t slen = strlen(suf);
    if (len <= slen) return false;
    return memcmp(s + len - slen, suf, slen) == 0;
}

size_t a7_dict_builtin_count(void) {
    return k_builtin_count;
}

bool a7_dict_builtin_get(size_t index, a7_dict_entry_t *out) {
    if (index >= k_builtin_count || !out) return false;
    fill_from_static(&k_builtin_dict[index], out);
    return true;
}

bool a7_dict_is_single_english_word(const char *text, char *out_clean, size_t out_sz) {
    char norm[64];
    if (!normalize_query(text, norm, sizeof(norm))) return false;
    /* Must contain at least one ASCII letter */
    bool has_alpha = false;
    for (size_t i = 0; norm[i]; i++) {
        if (is_ascii_alpha(norm[i])) {
            has_alpha = true;
            break;
        }
    }
    if (!has_alpha) return false;
    if (out_clean && out_sz > 0) copy_str(out_clean, out_sz, norm);
    return true;
}

bool a7_dict_lookup(const char *query,
                    a7_dict_entry_t *out,
                    char *matched_stem,
                    size_t stem_sz) {
    if (matched_stem && stem_sz > 0) matched_stem[0] = '\0';

    char w[64];
    if (!normalize_query(query, w, sizeof(w))) return false;

    /* 1. Direct exact match */
    if (lookup_exact(w, out)) return true;

    /* 2. Strip possessive 's */
    size_t len = strlen(w);
    char cand[68];
    if (len > 3 && w[len - 2] == '\'' && w[len - 1] == 's') {
        memcpy(cand, w, len - 2);
        cand[len - 2] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        copy_str(w, sizeof(w), cand);
        len = strlen(w);
    }

    /* 3. Irregular table lookup */
    for (size_t i = 0; i < k_irregular_count; i++) {
        if (strcmp(k_irregulars[i].form, w) == 0) {
            if (try_candidate(k_irregulars[i].lemma, out, matched_stem, stem_sz)) {
                return true;
            }
        }
    }

    /* 4. Regular English inflection stemming */
    if (ends_with(w, len, "ies") && len > 4) {
        memcpy(cand, w, len - 3);
        cand[len - 3] = 'y';
        cand[len - 2] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
    }
    if (ends_with(w, len, "ves") && len > 4) {
        memcpy(cand, w, len - 3);
        cand[len - 3] = 'f';
        cand[len - 2] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        cand[len - 2] = 'e';
        cand[len - 1] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
    }
    if (ends_with(w, len, "es") && len > 3) {
        memcpy(cand, w, len - 2);
        cand[len - 2] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
    }
    if (ends_with(w, len, "s") && len > 2 && w[len - 2] != 's') {
        memcpy(cand, w, len - 1);
        cand[len - 1] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
    }
    if (ends_with(w, len, "ied") && len > 4) {
        memcpy(cand, w, len - 3);
        cand[len - 3] = 'y';
        cand[len - 2] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
    }
    if (ends_with(w, len, "ed") && len > 3) {
        /* liked -> like */
        memcpy(cand, w, len - 1);
        cand[len - 1] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        /* played -> play */
        memcpy(cand, w, len - 2);
        cand[len - 2] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        /* stopped -> stop (doubled final consonant) */
        if (len > 4 && w[len - 3] == w[len - 4]) {
            memcpy(cand, w, len - 3);
            cand[len - 3] = '\0';
            if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        }
    }
    if (ends_with(w, len, "ing") && len > 4) {
        /* playing -> play */
        memcpy(cand, w, len - 3);
        cand[len - 3] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        /* making -> make */
        cand[len - 3] = 'e';
        cand[len - 2] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        /* running -> run */
        if (len > 5 && w[len - 4] == w[len - 5]) {
            memcpy(cand, w, len - 4);
            cand[len - 4] = '\0';
            if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        }
        /* lying -> lie */
        if (len > 4 && w[len - 4] == 'y') {
            memcpy(cand, w, len - 4);
            cand[len - 4] = 'i';
            cand[len - 3] = 'e';
            cand[len - 2] = '\0';
            if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        }
    }
    if (ends_with(w, len, "ier") && len > 4) {
        memcpy(cand, w, len - 3);
        cand[len - 3] = 'y';
        cand[len - 2] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
    }
    if (ends_with(w, len, "iest") && len > 5) {
        memcpy(cand, w, len - 4);
        cand[len - 4] = 'y';
        cand[len - 3] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
    }
    if (ends_with(w, len, "er") && len > 3) {
        memcpy(cand, w, len - 2);
        cand[len - 2] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        memcpy(cand, w, len - 1);
        cand[len - 1] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        if (len > 4 && w[len - 3] == w[len - 4]) {
            memcpy(cand, w, len - 3);
            cand[len - 3] = '\0';
            if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        }
    }
    if (ends_with(w, len, "est") && len > 4) {
        memcpy(cand, w, len - 3);
        cand[len - 3] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        memcpy(cand, w, len - 2);
        cand[len - 2] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        if (len > 5 && w[len - 4] == w[len - 5]) {
            memcpy(cand, w, len - 4);
            cand[len - 4] = '\0';
            if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
        }
    }
    if (ends_with(w, len, "ily") && len > 4) {
        memcpy(cand, w, len - 3);
        cand[len - 3] = 'y';
        cand[len - 2] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
    }
    if (ends_with(w, len, "ly") && len > 4) {
        memcpy(cand, w, len - 2);
        cand[len - 2] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
    }
    if (ends_with(w, len, "ness") && len > 5) {
        memcpy(cand, w, len - 4);
        cand[len - 4] = '\0';
        if (try_candidate(cand, out, matched_stem, stem_sz)) return true;
    }

    return false;
}

size_t a7_dict_search_prefix(const char *prefix,
                             a7_dict_entry_t *out,
                             size_t max_out) {
    if (!prefix || !out || max_out == 0) return 0;
    char p[64];
    if (!normalize_query(prefix, p, sizeof(p))) return 0;
    size_t plen = strlen(p);
    size_t found = 0;

    /* 1. Custom entries first */
    for (size_t i = 0; i < g_custom_count && found < max_out; i++) {
        if (strncmp(g_custom[i].word, p, plen) == 0) {
            out[found++] = g_custom[i];
        }
    }

    /* 2. Binary search lower bound in built-in table */
    size_t lo = 0;
    size_t hi = k_builtin_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(k_builtin_dict[mid].word, p) < 0) lo = mid + 1;
        else hi = mid;
    }
    for (size_t i = lo; i < k_builtin_count && found < max_out; i++) {
        if (strncmp(k_builtin_dict[i].word, p, plen) != 0) break;
        bool dup = false;
        for (size_t k = 0; k < found; k++) {
            if (strcmp(out[k].word, k_builtin_dict[i].word) == 0) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            fill_from_static(&k_builtin_dict[i], &out[found++]);
        }
    }
    return found;
}

static bool is_utf8_fullwidth_space(const char *s, size_t len) {
    return len >= 3u &&
           (unsigned char)s[0] == 0xE3u &&
           (unsigned char)s[1] == 0x80u &&
           (unsigned char)s[2] == 0x80u;
}

/* Return byte length of a Chinese/ASCII gloss separator at s[0..len-1], or 0. */
static size_t cn_sep_len(const char *s, size_t len) {
    if (len == 0u) return 0u;
    unsigned char b0 = (unsigned char)s[0];
    if (b0 == ';' || b0 == ',' || b0 == '/') return 1u;
    if (len >= 3u) {
        unsigned char b1 = (unsigned char)s[1];
        unsigned char b2 = (unsigned char)s[2];
        /* ； (EF BC 9B), ， (EF BC 8C), 、 (E3 80 81) */
        if (b0 == 0xEFu && b1 == 0xBCu && (b2 == 0x9Bu || b2 == 0x8Cu)) return 3u;
        if (b0 == 0xE3u && b1 == 0x80u && b2 == 0x81u) return 3u;
    }
    return 0u;
}

/* Trim leading/trailing ASCII whitespace and UTF-8 ideographic space (U+3000). */
static void cn_trim_span(const char *s, size_t len, const char **out_ptr, size_t *out_len) {
    size_t a = 0u;
    size_t b = len;
    while (a < b) {
        if (is_ascii_space(s[a])) {
            a++;
        } else if (is_utf8_fullwidth_space(s + a, b - a)) {
            a += 3u;
        } else {
            break;
        }
    }
    while (b > a) {
        if (is_ascii_space(s[b - 1u])) {
            b--;
        } else if (b - a >= 3u && is_utf8_fullwidth_space(s + b - 3u, 3u)) {
            b -= 3u;
        } else {
            break;
        }
    }
    *out_ptr = s + a;
    *out_len = b - a;
}

/* Compute match priority score for `meaning` against trimmed query `q` (length `qlen`).
 * Returns 0 if no match, otherwise higher score = better match. */
static int score_cn_meaning(const char *meaning, const char *q, size_t qlen) {
    if (!meaning || !meaning[0] || !q || qlen == 0u) return 0;
    if (!strstr(meaning, q)) return 0;

    size_t mlen = strlen(meaning);
    const char *mptr = NULL;
    size_t mtrimmed = 0u;
    cn_trim_span(meaning, mlen, &mptr, &mtrimmed);
    if (mtrimmed == qlen && memcmp(mptr, q, qlen) == 0) {
        return 420;
    }

    int best = 100; /* General substring match */
    size_t pos = 0u;
    int seg_idx = 0;

    while (pos <= mlen) {
        size_t start = pos;
        while (pos < mlen && cn_sep_len(meaning + pos, mlen - pos) == 0u) {
            pos++;
        }
        size_t raw_len = pos - start;

        const char *seg = NULL;
        size_t seglen = 0u;
        cn_trim_span(meaning + start, raw_len, &seg, &seglen);

        if (seglen > 0u) {
            int bonus = (seg_idx == 0) ? 10 : 0;
            if (seglen == qlen && memcmp(seg, q, qlen) == 0) {
                int sc = 400 + bonus;
                if (sc > best) best = sc;
            } else {
                /* Also check segment core before opening parenthesis `（` or `(` */
                size_t core_len = seglen;
                for (size_t k = 0u; k < seglen; k++) {
                    if (seg[k] == '(' ||
                        (k + 2u < seglen &&
                         (unsigned char)seg[k] == 0xEFu &&
                         (unsigned char)seg[k + 1u] == 0xBCu &&
                         (unsigned char)seg[k + 2u] == 0x88u)) {
                        core_len = k;
                        break;
                    }
                }
                const char *core = NULL;
                size_t clen = 0u;
                cn_trim_span(seg, core_len, &core, &clen);
                if (clen == qlen && memcmp(core, q, qlen) == 0) {
                    int sc = 300 + bonus;
                    if (sc > best) best = sc;
                } else if (seglen > qlen && memcmp(seg, q, qlen) == 0) {
                    int sc = 200 + bonus;
                    if (sc > best) best = sc;
                }
            }
            seg_idx++;
        }

        if (pos >= mlen) break;
        size_t sep = cn_sep_len(meaning + pos, mlen - pos);
        pos += (sep > 0u) ? sep : 1u;
    }

    return best;
}

typedef struct {
    int    score;
    size_t meaning_len;
    size_t idx;
    bool   from_custom;
} cn_match_t;

static const char *cn_match_word(const cn_match_t *m) {
    return m->from_custom ? g_custom[m->idx].word : k_builtin_dict[m->idx].word;
}

static int cmp_cn_match(const void *va, const void *vb) {
    const cn_match_t *a = (const cn_match_t *)va;
    const cn_match_t *b = (const cn_match_t *)vb;
    if (a->score != b->score) return (b->score > a->score) ? 1 : -1;
    if (a->meaning_len != b->meaning_len) return (a->meaning_len < b->meaning_len) ? -1 : 1;
    if (a->from_custom != b->from_custom) return a->from_custom ? -1 : 1;
    return strcmp(cn_match_word(a), cn_match_word(b));
}

size_t a7_dict_search_cn(const char *cn_query,
                         a7_dict_entry_t *out,
                         size_t max_out) {
    if (!cn_query || !out || max_out == 0u) return 0u;

    const char *qptr = NULL;
    size_t qlen = 0u;
    cn_trim_span(cn_query, strlen(cn_query), &qptr, &qlen);
    if (qlen == 0u) return 0u;

    char qbuf[128];
    if (qlen >= sizeof(qbuf)) qlen = sizeof(qbuf) - 1u;
    memcpy(qbuf, qptr, qlen);
    qbuf[qlen] = '\0';

    size_t cap = 32u;
    size_t count = 0u;
    cn_match_t *matches = (cn_match_t *)malloc(cap * sizeof(cn_match_t));
    if (!matches) return 0u;

    /* 1. Search loaded custom TSV entries first */
    for (size_t i = 0u; i < g_custom_count; i++) {
        int sc = score_cn_meaning(g_custom[i].meaning, qbuf, qlen);
        if (sc <= 0) continue;

        size_t mlen = strlen(g_custom[i].meaning);
        bool updated = false;
        for (size_t k = 0u; k < count; k++) {
            if (strcmp(cn_match_word(&matches[k]), g_custom[i].word) == 0) {
                if (sc > matches[k].score ||
                    (sc == matches[k].score && mlen < matches[k].meaning_len)) {
                    matches[k].score = sc;
                    matches[k].meaning_len = mlen;
                    matches[k].idx = i;
                    matches[k].from_custom = true;
                }
                updated = true;
                break;
            }
        }
        if (updated) continue;

        if (count >= cap) {
            size_t ncap = cap * 2u;
            cn_match_t *nb = (cn_match_t *)realloc(matches, ncap * sizeof(cn_match_t));
            if (!nb) break;
            matches = nb;
            cap = ncap;
        }
        matches[count].score = sc;
        matches[count].meaning_len = mlen;
        matches[count].idx = i;
        matches[count].from_custom = true;
        count++;
    }

    size_t custom_match_count = count;

    /* 2. Search built-in static lexicon, deduplicating against matched custom words */
    for (size_t i = 0u; i < k_builtin_count; i++) {
        int sc = score_cn_meaning(k_builtin_dict[i].meaning, qbuf, qlen);
        if (sc <= 0) continue;

        bool dup = false;
        for (size_t k = 0u; k < custom_match_count; k++) {
            if (strcmp(g_custom[matches[k].idx].word, k_builtin_dict[i].word) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        if (count >= cap) {
            size_t ncap = cap * 2u;
            cn_match_t *nb = (cn_match_t *)realloc(matches, ncap * sizeof(cn_match_t));
            if (!nb) break;
            matches = nb;
            cap = ncap;
        }
        matches[count].score = sc;
        matches[count].meaning_len = strlen(k_builtin_dict[i].meaning);
        matches[count].idx = i;
        matches[count].from_custom = false;
        count++;
    }

    if (count > 1u) {
        qsort(matches, count, sizeof(cn_match_t), cmp_cn_match);
    }

    size_t out_n = (count < max_out) ? count : max_out;
    for (size_t i = 0u; i < out_n; i++) {
        if (matches[i].from_custom) {
            out[i] = g_custom[matches[i].idx];
        } else {
            fill_from_static(&k_builtin_dict[matches[i].idx], &out[i]);
        }
    }

    free(matches);
    return out_n;
}

void a7_dict_unload_custom(void) {
    free(g_custom);
    g_custom = NULL;
    g_custom_count = 0;
}

size_t a7_dict_custom_count(void) {
    return g_custom_count;
}

bool a7_dict_load_custom(const char *tsv_path) {
    if (!tsv_path || !tsv_path[0]) tsv_path = A7OS_DICT_CUSTOM_PATH;
    FILE *fp = fopen(tsv_path, "r");
    if (!fp) return false;

    a7_dict_unload_custom();
    size_t cap = 64;
    g_custom = (a7_dict_entry_t *)calloc(cap, sizeof(a7_dict_entry_t));
    if (!g_custom) {
        fclose(fp);
        return false;
    }

    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
        if (l == 0 || line[0] == '#') continue;

        /* Split on TAB: word \t phonetic \t pos \t meaning [\t example] */
        char *cols[5] = {NULL, NULL, NULL, NULL, NULL};
        int nc = 0;
        char *cur = line;
        while (nc < 5) {
            cols[nc++] = cur;
            char *tab = strchr(cur, '\t');
            if (!tab) break;
            *tab = '\0';
            cur = tab + 1;
        }
        if (nc < 2) continue;

        char w[64];
        if (!normalize_query(cols[0], w, sizeof(w))) continue;

        if (g_custom_count >= cap) {
            if (cap >= 4096) break; /* Cap RAM footprint on RV1106G */
            cap *= 2;
            a7_dict_entry_t *nb = (a7_dict_entry_t *)realloc(g_custom, cap * sizeof(a7_dict_entry_t));
            if (!nb) break;
            g_custom = nb;
        }

        a7_dict_entry_t *e = &g_custom[g_custom_count++];
        memset(e, 0, sizeof(*e));
        copy_str(e->word, sizeof(e->word), w);
        if (nc == 2) {
            /* Minimal format: word \t meaning */
            copy_str(e->meaning, sizeof(e->meaning), cols[1]);
        } else if (nc == 3) {
            copy_str(e->pos, sizeof(e->pos), cols[1]);
            copy_str(e->meaning, sizeof(e->meaning), cols[2]);
        } else {
            copy_str(e->phonetic, sizeof(e->phonetic), cols[1]);
            copy_str(e->pos, sizeof(e->pos), cols[2]);
            copy_str(e->meaning, sizeof(e->meaning), cols[3]);
            if (nc >= 5) copy_str(e->example, sizeof(e->example), cols[4]);
        }
        e->from_custom = true;
    }

    fclose(fp);
    return g_custom_count > 0;
}
