#pragma once

// 裁判系统自定义 UI 的图形基元（发送端）
//
// 依据《RoboMaster 2027 机甲大师高校系列赛通信协议 V1.0.0》：
//   - 自定义 UI 走主命令码 0x0301（机器人交互数据），不是 0x0101
//   - 子内容 ID：0x0100 删除图层，0x0101 单个图形，0x0110 字符图形
//   - 字符图形 = 15 字节图形配置 + 30 字节文本
//   - 坐标原点在左下角，右上角为 (1920, 1080)
//   - 0x0301 上行频率上限 30 Hz
//
// 本文件只管"怎么画"，不含任何业务逻辑；仪表盘见 ui_dashboard.hpp。
// 发送使用非阻塞 DMA：上一帧没发完就丢弃本帧，绝不在任务里阻塞。

#include "referee_ui.hpp"
#include <cstddef>
#include <cstdint>

namespace ui
{
    using referee_ui::SendStats;
    using referee_ui::stats;

    /// 颜色（协议 11.4）
    enum Color : std::uint8_t
    {
        kOwn = 0,     ///< 己方色（红方显示红色）
        kYellow = 1,
        kGreen = 2,
        kOrange = 3,
        kPurple = 4,
        kPink = 5,
        kCyan = 6,
        kBlack = 7,
        kWhite = 8,
    };

    /// 图形类型（协议 11.4）
    enum FigureType : std::uint8_t
    {
        kLine = 0,
        kRect = 1,
        kCircle = 2,
        kEllipse = 3,
        kArc = 4,
        kFloat = 5,
        kInt = 6,
        kChar = 7,
    };

    /// 操作类型
    enum Operate : std::uint8_t
    {
        kAdd = 1,
        kModify = 2,
        kDelete = 3,
    };

    namespace detail
    {
        /// 图形配置（15 字节）：按位域手工拼装，避免依赖编译器位域布局。
        struct Figure
        {
            std::uint8_t name[3]{};
            std::uint32_t operate_type = 1;
            std::uint32_t figure_type = 7;
            std::uint32_t layer = 0;
            std::uint32_t color = 1;
            std::uint32_t details_a = 20;
            std::uint32_t details_b = 0;
            std::uint32_t width = 2;
            std::uint32_t start_x = 0;
            std::uint32_t start_y = 0;
            std::uint32_t details_c = 0;
            std::uint32_t details_d = 0;
            std::uint32_t details_e = 0;
        };

        /// 把位域打包成 15 字节（3 字节名字 + 12 字节位域），按协议位序自低到高。
        ///   word0 (bits  0-31): operate(3) type(3) layer(4) color(4) details_a(9) details_b(9)
        ///   word1 (bits 32-63): width(10) start_x(11) start_y(11)
        ///   word2 (bits 64-95): details_c(10) details_d(11) details_e(11)
        inline void packFigure(const Figure& f, std::uint8_t* out)
        {
            out[0] = f.name[0];
            out[1] = f.name[1];
            out[2] = f.name[2];

            const std::uint32_t w0 =
                ((f.operate_type & 0x7u)        <<  0) |
                ((f.figure_type  & 0x7u)        <<  3) |
                ((f.layer        & 0xFu)        <<  6) |
                ((f.color        & 0xFu)        << 10) |
                ((f.details_a    & 0x1FFu)      << 14) |
                ((f.details_b    & 0x1FFu)      << 23);
            const std::uint32_t w1 =
                ((f.width        & 0x3FFu)      <<  0) |
                ((f.start_x      & 0x7FFu)      << 10) |
                ((f.start_y      & 0x7FFu)      << 21);
            const std::uint32_t w2 =
                ((f.details_c    & 0x3FFu)      <<  0) |
                ((f.details_d    & 0x7FFu)      << 10) |
                ((f.details_e    & 0x7FFu)      << 21);

            out[ 3] = static_cast<std::uint8_t>((w0      ) & 0xFFu);
            out[ 4] = static_cast<std::uint8_t>((w0 >>  8) & 0xFFu);
            out[ 5] = static_cast<std::uint8_t>((w0 >> 16) & 0xFFu);
            out[ 6] = static_cast<std::uint8_t>((w0 >> 24) & 0xFFu);
            out[ 7] = static_cast<std::uint8_t>((w1      ) & 0xFFu);
            out[ 8] = static_cast<std::uint8_t>((w1 >>  8) & 0xFFu);
            out[ 9] = static_cast<std::uint8_t>((w1 >> 16) & 0xFFu);
            out[10] = static_cast<std::uint8_t>((w1 >> 24) & 0xFFu);
            out[11] = static_cast<std::uint8_t>((w2      ) & 0xFFu);
            out[12] = static_cast<std::uint8_t>((w2 >>  8) & 0xFFu);
            out[13] = static_cast<std::uint8_t>((w2 >> 16) & 0xFFu);
            out[14] = static_cast<std::uint8_t>((w2 >> 24) & 0xFFu);
        }

        using referee_ui::sendFrame;

        /// 组装 6 字节交互数据头 + 调用方数据
        inline std::uint8_t* header(std::uint8_t* payload, std::uint16_t data_cmd_id)
        {
            payload[0] = static_cast<std::uint8_t>(data_cmd_id & 0xFFu);
            payload[1] = static_cast<std::uint8_t>((data_cmd_id >> 8) & 0xFFu);
            return payload + 6;
        }
    } // namespace detail

    // ---- 对外图形接口 ------------------------------------------------------

    /// 字符图形（0x0110）：15 字节配置 + 30 字节文本
    inline bool drawText(std::uint8_t layer, std::uint8_t color, const char* name3,
                         std::uint16_t x, std::uint16_t y, std::uint8_t font_size,
                         const char* text, std::uint8_t operate = detail::Figure{}.operate_type,
                         std::uint16_t stroke = detail::Figure{}.width)
    {
        using namespace detail;

        std::size_t n = 0;
        while (n < 30 && text[n] != '\0')
            ++n;

        std::uint8_t payload[6 + 45]{};
        std::uint8_t* fig_out = header(payload, 0x0110);

        Figure f{};
        f.name[0] = static_cast<std::uint8_t>(name3[0]);
        f.name[1] = static_cast<std::uint8_t>(name3[1]);
        f.name[2] = static_cast<std::uint8_t>(name3[2]);
        f.operate_type = operate;
        f.figure_type = kChar;
        f.layer = layer;
        f.color = color;
        f.details_a = font_size;
        f.details_b = static_cast<std::uint32_t>(n);
        f.width = stroke;
        f.start_x = x;
        f.start_y = y;

        packFigure(f, fig_out);
        for (std::size_t i = 0; i < n; ++i)
            fig_out[15 + i] = static_cast<std::uint8_t>(text[i]);

        return sendFrame(payload, static_cast<std::uint16_t>(6 + 45));
    }

    /// 单图形（0x0101）：直线 / 矩形 / 正圆，end 或半径按类型解释
    inline bool drawShape(std::uint8_t layer, std::uint8_t color, const char* name3,
                          std::uint8_t figure_type, std::uint16_t x, std::uint16_t y,
                          std::uint16_t d, std::uint16_t e, std::uint16_t width,
                          std::uint8_t operate = detail::Figure{}.operate_type)
    {
        using namespace detail;

        std::uint8_t payload[6 + 15]{};
        std::uint8_t* fig_out = header(payload, 0x0101);

        Figure f{};
        f.name[0] = static_cast<std::uint8_t>(name3[0]);
        f.name[1] = static_cast<std::uint8_t>(name3[1]);
        f.name[2] = static_cast<std::uint8_t>(name3[2]);
        f.operate_type = operate;
        f.figure_type = figure_type;
        f.layer = layer;
        f.color = color;
        f.width = width;
        f.start_x = x;
        f.start_y = y;
        f.details_d = d;
        f.details_e = e;

        packFigure(f, fig_out);
        return sendFrame(payload, static_cast<std::uint16_t>(6 + 15));
    }

    /// 删除整层（0x0100）
    inline bool deleteLayer(std::uint8_t layer)
    {
        using namespace detail;
        std::uint8_t payload[8]{};
        (void)header(payload, 0x0100);
        payload[6] = 1;   // 删除图层
        payload[7] = layer;
        return sendFrame(payload, 8);
    }

} // namespace ui
