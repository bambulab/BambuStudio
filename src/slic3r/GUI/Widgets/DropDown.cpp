#include "DropDown.hpp"
#include "Label.hpp"

#include <algorithm>
#include <cstdio>
#include <wx/display.h>
#include <wx/dcbuffer.h>
#include <wx/dcgraph.h>

#ifdef __WXGTK__
#include <gtk/gtk.h>
#endif

#include <set>

wxDEFINE_EVENT(EVT_DISMISS, wxCommandEvent);

BEGIN_EVENT_TABLE(DropDown, PopupWindow)

EVT_LEFT_DOWN(DropDown::mouseDown)
EVT_LEFT_UP(DropDown::mouseReleased)
EVT_MOUSE_CAPTURE_LOST(DropDown::mouseCaptureLost)
EVT_MOTION(DropDown::mouseMove)
EVT_MOUSEWHEEL(DropDown::mouseWheelMoved)

// catch paint events
EVT_PAINT(DropDown::paintEvent)

END_EVENT_TABLE()

/*
 * Called by the system of by wxWidgets when the panel needs
 * to be redrawn. You can also trigger this call by
 * calling Refresh()/Update().
 */

DropDown::DropDown(std::vector<Item> &items)
    : items(items)
    , state_handler(this)
    , border_color(0xDBDBDB)
    , text_color(std::make_pair(0x909090, (int) StateColor::Disabled),
        std::make_pair(0x363636, (int) StateColor::Normal))
    , selector_border_color(std::make_pair(0x00AE42, (int) StateColor::Hovered),
        std::make_pair(*wxWHITE, (int) StateColor::Normal))
    , selector_background_color(std::make_pair(0xEDFAF2, (int) StateColor::Checked),
        std::make_pair(*wxWHITE, (int) StateColor::Normal))
{
}

DropDown::DropDown(wxWindow *parent, std::vector<Item> &items, long style)
    : DropDown(items)
{
    Create(parent, style);
}

void DropDown::Create(wxWindow *parent, long style)
{
    PopupWindow::Create(parent, wxPU_CONTAINS_CONTROLS);
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetBackgroundColour(StateColor::darkModeColorFor(*wxWHITE));
    state_handler.attach({&border_color, &text_color, &selector_border_color, &selector_background_color});
    state_handler.update_binds();
    if ((style & DD_NO_CHECK_ICON) == 0)
        check_bitmap = ScalableBitmap(this, "checked", 16);
    arrow_bitmap = ScalableBitmap(this, "hms_arrow", 16);
    // Square corners to match the closed combo's own synced badge (Plater.cpp sets "badge_square"
    // via SetBadgeIcon()) -- DD_ITEM_STYLE_SYNCED has no other consumer, so this is safe to hardcode.
    synced_bitmap = ScalableBitmap(this, "badge_square", 14);
    text_off = style & DD_NO_TEXT;

    // BBS set default font
    SetFont(Label::Body_14);
#ifdef __WXOSX__
    // PopupWindow releases mouse on idle, which may cause various problems,
    //  such as losting mouse move, and dismissing soon on first LEFT_DOWN event.
    Bind(wxEVT_IDLE, [] (wxIdleEvent & evt) {});
#endif
}

void DropDown::Invalidate(bool clear)
{
    if (clear) {
        selection = hover_item = -1;
        offset = wxPoint();
    }
    assert(selection < (int) items.size());
    need_sync = true;
}

void DropDown::SetSelection(int n)
{
    if (n >= (int) items.size())
        n = -1;
    if (selection == n) return;
    selection = n;
    if (need_sync) { // for icon Size
        messureSize();
        need_sync = true;
    }
    if (subDropDown)
        subDropDown->SetSelection(n);
    paintNow();
}

wxString DropDown::GetValue() const
{
    return selection >= 0 ? items[selection].text : wxString();
}

void DropDown::SetValue(const wxString &value)
{
    auto i    = std::find_if(items.begin(), items.end(), [&value](Item & item) { return item.text == value; });
    selection = i == items.end() ? -1 : std::distance(items.begin(), i);
}

void DropDown::SetCornerRadius(double radius)
{
    this->radius = radius;
    paintNow();
}

void DropDown::SetBorderColor(StateColor const &color)
{
    border_color = color;
    state_handler.update_binds();
    paintNow();
}

void DropDown::SetSelectorBorderColor(StateColor const &color)
{
    selector_border_color = color;
    state_handler.update_binds();
    paintNow();
}

void DropDown::SetTextColor(StateColor const &color)
{
    text_color = color;
    state_handler.update_binds();
    paintNow();
}

void DropDown::SetSelectorBackgroundColor(StateColor const &color)
{
    selector_background_color = color;
    state_handler.update_binds();
    paintNow();
}

void DropDown::SetUseContentWidth(bool use, bool limit_max_content_width)
{
    if (use_content_width == use)
        return;
    use_content_width = use;
    this->limit_max_content_width = limit_max_content_width;
    need_sync = true;
    messureSize();
}

void DropDown::SetAlignIcon(bool align) { align_icon = align; }

void DropDown::SetTrailingPadding(int padding)
{
    if (trailing_padding == padding)
        return;
    trailing_padding = padding;
    need_sync = true;
    messureSize();
}

void DropDown::Rescale()
{
    need_sync = true;
}

bool DropDown::HasDismissLongTime()
{
    auto now = boost::posix_time::microsec_clock::universal_time();
    return !IsShown() &&
        (now - dismissTime).total_milliseconds() >= 20;
}

void DropDown::paintEvent(wxPaintEvent& evt)
{
    // depending on your system you may need to look at double-buffered dcs
    wxBufferedPaintDC dc(this);
    render(dc);
}

/*
 * Alternatively, you can use a clientDC to paint on the panel
 * at any time. Using this generally does not free you from
 * catching paint events, since it is possible that e.g. the window
 * manager throws away your drawing when the window comes to the
 * background, and expects you will redraw it when the window comes
 * back (by sending a paint event).
 */
void DropDown::paintNow()
{
    // depending on your system you may need to look at double-buffered dcs
    //wxClientDC dc(this);
    //render(dc);
    Refresh();
}

static wxSize GetBmpSize(wxBitmap & bmp)
{
    if (!bmp.IsOk())
        return wxSize(0, 0);
#ifdef __APPLE__
    return bmp.GetScaledSize();
#else
    return bmp.GetSize();
#endif
}

static void _DrawSplitItem(const wxWindow* w, wxDC& dc, wxString split_text, wxPoint start_pt, int item_width, int item_height)
{
    // save dc
    auto pre_clr = dc.GetTextForeground();
    auto pre_pen = dc.GetPen();
    dc.SetTextForeground(StateColor::darkModeColorFor(wxColour(172, 172, 172)));
    dc.SetPen(StateColor::darkModeColorFor(wxColour(166, 169, 170)));
    // miner font
    auto font = w->GetFont();
    font.SetPointSize(font.GetPointSize() - 3);
    dc.SetFont(font);

    int spacing = w->FromDIP(8);

    if (!split_text.empty())// Paiting: text + spacing + line + spacing
    {
        int max_content_width = item_width - start_pt.x - 2 * spacing;
        wxSize tSize = dc.GetMultiLineTextExtent(split_text);
        if (tSize.x > max_content_width)
        {
            split_text = wxControl::Ellipsize(split_text, dc, wxELLIPSIZE_END, max_content_width);
            tSize = dc.GetMultiLineTextExtent(split_text);
        }

        dc.SetFont(font);
        dc.DrawText(split_text, start_pt);

        int line_width = item_width - start_pt.x - tSize.x - 2 * spacing;
        int line_y = start_pt.y + (tSize.GetHeight() / 2);
        dc.DrawLine(start_pt.x + tSize.x + spacing, line_y, start_pt.x + tSize.x + line_width + spacing, line_y);// draw right line
    }
    else// Paiting: line + spacing
    {
        int line_y = start_pt.y + (item_height / 2);
        int line_width = item_width - start_pt.x - spacing;
        dc.DrawLine(start_pt.x, line_y, start_pt.x + line_width, line_y);// draw line
    }

    // restore dc
    dc.SetTextForeground(pre_clr);
    dc.SetPen(pre_pen);
    dc.SetFont(w->GetFont());
}

/*
 * Here we do the actual rendering. I put it in a separate
 * method so that it can work no matter what type of DC
 * (e.g. wxPaintDC or wxClientDC) is used.
 */
void DropDown::render(wxDC &dc)
{
    if (items.size() == 0) return;
    int states = state_handler.states();
    if (subDropDown)
        states |= subDropDown->state_handler.states();
    dc.SetPen(wxPen(border_color.colorForStates(states)));
    dc.SetBrush(wxBrush(StateColor::darkModeColorFor(GetBackgroundColour())));
    // if (GetWindowStyle() & wxBORDER_NONE)
    //    dc.SetPen(wxNullPen);

    // draw background
    wxSize size = GetSize();
    if (radius == 0)
        dc.DrawRectangle(0, 0, size.x, size.y);
    else
        dc.DrawRoundedRectangle(0, 0, size.x, size.y, radius);

    int selected_item = selectedItem();
    int hover_index   = hoverIndex();

    // draw hover rectangle
    wxRect rcContent = {{0, offset.y}, rowSize};
    if (hover_item >= 0 && (states & StateColor::Hovered) && (hover_index < 0 || !(items[hover_index].style & (DD_ITEM_STYLE_SPLIT_ITEM | DD_ITEM_STYLE_DISABLED)))) {
        rcContent.y += rowSize.y * hover_item;
        if (rcContent.GetBottom() > 0 && rcContent.y < size.y) {
            if (selected_item == hover_item)
                dc.SetBrush(wxBrush(selector_background_color.colorForStates(states | StateColor::Checked)));
            dc.SetPen(wxPen(selector_border_color.colorForStates(states)));
            rcContent.Deflate(4, 1);
            dc.DrawRectangle(rcContent);
            rcContent.Inflate(4, 1);
        }
        rcContent.y = offset.y;
    }
    // draw checked rectangle
    if (selected_item >= 0 && (selected_item != hover_item || (states & StateColor::Hovered) == 0)) {
        rcContent.y += rowSize.y * selected_item;
        if (rcContent.GetBottom() > 0 && rcContent.y < size.y) {
            dc.SetBrush(wxBrush(selector_background_color.colorForStates(states | StateColor::Checked)));
            dc.SetPen(wxPen(selector_background_color.colorForStates(states)));
            rcContent.Deflate(4, 1);
            dc.DrawRectangle(rcContent);
            rcContent.Inflate(4, 1);
        }
        rcContent.y = offset.y;
    }
    dc.SetBrush(*wxTRANSPARENT_BRUSH);
    {
        wxSize offset = (rowSize - textSize) / 2;
        rcContent.Deflate(0, offset.y);
    }

    // draw position bar
    if (rowSize.y * count > size.y) {
        int    height = rowSize.y * count;
        wxRect rect = {size.x - 6, -offset.y * size.y / height, 4,
                       size.y * size.y / height};
        dc.SetPen(wxPen(border_color.defaultColor()));
        dc.SetBrush(wxBrush(*wxLIGHT_GREY));
        dc.DrawRoundedRectangle(rect, 2);
        rcContent.width -= 6;
    }

    // draw check icon
    rcContent.x += 5;
    rcContent.width -= 5;
    if (check_bitmap.bmp().IsOk()) {
        auto szBmp = check_bitmap.GetBmpSize();
        if (selected_item >= 0) {
            wxPoint pt = rcContent.GetLeftTop();
            pt.y += (rcContent.height - szBmp.y) / 2;
            pt.y += rowSize.y * selected_item;
            if (pt.y + szBmp.y > 0 && pt.y < size.y)
                dc.DrawBitmap(check_bitmap.bmp(), pt);
        }
        rcContent.x += szBmp.x + 5;
        rcContent.width -= szBmp.x + 5;
    }

    const int suffix_pad = FromDIP(16);
    int suffix_col = 0;
    if (!text_off) {
        dc.SetFont(::Label::Body_13);
        for (const auto &item : items) {
            if (item.suffix.IsEmpty() || (item.style & DD_ITEM_STYLE_SPLIT_ITEM))
                continue;
            suffix_col = std::max(suffix_col, dc.GetTextExtent(item.suffix).GetWidth());
        }
    }
    dc.SetFont(GetFont());
    const int suffix_gap = suffix_col > 0 ? FromDIP(12) : 0;
    // The synced badge shares the row's right edge with the suffix, so the suffix column moves left
    // of the badge on every row; this keeps suffixes aligned whether or not a row is synced.
    const int suffix_badge_col = suffix_col > 0 ? synced_badge_width() : 0;

    std::set<wxString> groups;
    // draw texts & icons
    int index = 0;
    for (int i = 0; i < items.size(); ++i) {
        auto &item = items[i];
        int states2 = states;
        bool is_dimmed = (item.style & DD_ITEM_STYLE_DIMMED) != 0;
        if ((item.style & DD_ITEM_STYLE_DISABLED) != 0)
            states2 &= ~StateColor::Enabled;
        // Skip by group
        if (group.IsEmpty()) {
            if (!item.group.IsEmpty()) {
                if (groups.find(item.group) != groups.end())
                    continue;
                groups.insert(item.group);
                if (!item.group.IsEmpty()) {
                    states2 |= StateColor::Enabled;
                }
            }
        } else {
            if (item.group != group)
                continue;
        }
        bool is_hover = index == hover_item;
        ++index;
        if (rcContent.GetBottom() < 0) {
            rcContent.y += rowSize.y;
            continue;
        }
        if (rcContent.y > size.y) break;
        wxPoint pt   = rcContent.GetLeftTop();

        if (item.style & DD_ITEM_STYLE_SPLIT_ITEM) {
            _DrawSplitItem(this, dc, item.text, pt, rowSize.GetWidth(), rowSize.GetHeight());
            rcContent.y += rowSize.GetHeight();
            continue;
        }

        const bool is_top_level_group = group.IsEmpty() && !item.group.IsEmpty();
        auto &  icon  = item.icon;
        auto size2 = GetBmpSize(icon);
        if (iconSize.x > 0) {
            if (!is_top_level_group && icon.IsOk()) {
                pt.y += (rcContent.height - size2.y) / 2;
                dc.DrawBitmap(icon, pt);
            }
            pt.x += iconSize.x + 5;
            pt.y = rcContent.y;
        } else if (!is_top_level_group && icon.IsOk()) {
            pt.y += (rcContent.height - size2.y) / 2;
            dc.DrawBitmap(icon, pt);
            pt.x += size2.x + 5;
            pt.y = rcContent.y;
        }
        // When the icon is a full-row pre-rendered bitmap (height >> text height),
        // it already contains all text; skip drawing text on top to avoid duplicates.
        const bool icon_fills_row = !is_top_level_group && icon.IsOk()
                                    && size2.y > textSize.y * 2;
        auto strip_brand_prefix = [](const wxString &text, const wxString &grp) -> wxString {
            if (grp.EndsWith(' ')) return text;
            wxString prefix = grp.BeforeFirst(' ');
            if (prefix.IsEmpty()) prefix = grp;
            if (text.StartsWith(prefix))
                return text.substr(prefix.size()).Trim(false);
            return text;
        };
        auto text = group.IsEmpty()
                        ? (item.group.IsEmpty() ? item.text : item.group)
                        : strip_brand_prefix(item.text, group);
        if (!text_off && !text.IsEmpty() && !icon_fills_row) {
            int text_right = rcContent.GetRight();
            if (suffix_col > 0 && !item.suffix.IsEmpty())
                text_right -= suffix_badge_col + suffix_col + suffix_gap + suffix_pad;
            else if ((item.style & DD_ITEM_STYLE_SYNCED) != 0 && synced_bitmap.bmp().IsOk())
                text_right -= synced_bitmap.GetBmpSize().x + 5;
            wxSize tSize = dc.GetMultiLineTextExtent(text);
            if (pt.x + tSize.x > text_right) {
                if (is_hover && item.tip.IsEmpty())
                    SetToolTip(text);
                int avail = text_right - pt.x;
                if (avail < FromDIP(20))
                    avail = FromDIP(20);
                text = wxControl::Ellipsize(text, dc, wxELLIPSIZE_END, avail);
            }
            pt.y += (rcContent.height - textSize.y) / 2;
            dc.SetFont(GetFont());
            dc.SetTextForeground(is_dimmed ? wxColour(0xCE, 0xCE, 0xCE) : text_color.colorForStates(states2));
            dc.DrawText(text, pt);
            if (!item.suffix.IsEmpty()) {
                dc.SetFont(::Label::Body_13);
                const wxSize sSize = dc.GetTextExtent(item.suffix);
                // Left edge of the shared column, so every suffix starts at the same x.
                const int    sx    = rcContent.GetRight() - suffix_badge_col - suffix_pad - suffix_col;
                const int    sy    = rcContent.y + (rcContent.height - sSize.GetHeight()) / 2;
                dc.SetTextForeground(StateColor::darkModeColorFor(wxColour("#ACACAC")));
                dc.DrawText(item.suffix, wxPoint(sx, sy));
                dc.SetFont(GetFont());
            }
            if (group.IsEmpty() && !item.group.IsEmpty()) {
                auto szBmp = arrow_bitmap.GetBmpSize();
                pt.x = rcContent.GetRight() - szBmp.x - 5;
                pt.y = rcContent.y + (rcContent.height - szBmp.y) / 2;
                dc.DrawBitmap(arrow_bitmap.bmp(), pt);
            }
        }
        if ((item.style & DD_ITEM_STYLE_SYNCED) != 0 && synced_bitmap.bmp().IsOk()) {
            auto szBmp = synced_bitmap.GetBmpSize();
            wxPoint ptBadge(rcContent.GetRight() - szBmp.x, rcContent.y + (rcContent.height - szBmp.y) / 2);
            dc.DrawBitmap(synced_bitmap.bmp(), ptBadge);
        }
        rcContent.y += rowSize.y;
    }
}

int DropDown::synced_badge_width() const
{
    if (!synced_bitmap.bmp().IsOk())
        return 0;
    for (const auto &item : items)
        if ((item.style & DD_ITEM_STYLE_SYNCED) != 0)
            return synced_bitmap.GetBmpSize().x + FromDIP(4);
    return 0;
}

int DropDown::hoverIndex()
{
    if (hover_item < 0)
        return -1;
    if (count == items.size()) {
        // Fast path assumes "count == items.size() implies no grouping folded any rows".
        // That's true when items are truly flat, but a group with exactly one member
        // makes count and items.size() coincide by accident — in that case we'd need to
        // encode the group-header row as -i-2, not return it as a positive index. Only
        // keep the shortcut when the top-level view actually has no group headers.
        bool any_grouped_at_top_level = false;
        if (group.IsEmpty()) {
            for (const auto &item : items)
                if (!item.group.IsEmpty()) { any_grouped_at_top_level = true; break; }
        }
        if (!any_grouped_at_top_level)
            return hover_item;
    }
    int index = -1;
    std::set<wxString> groups;
    for (int i = 0; i < items.size(); ++i) {
        auto &item = items[i];
        // Skip by group
        if (group.IsEmpty()) {
            if (!item.group.IsEmpty()) {
                if (groups.find(item.group) == groups.end())
                    groups.insert(item.group);
                else
                    continue;
            }
        } else {
            if (item.group != group)
                continue;
        }
        if (++index == hover_item)
            return (item.group.IsEmpty() || !group.IsEmpty()) ? i : -i - 2;
    }
    return -1;
}

int DropDown::selectedItem()
{
    if (selection < 0)
        return -1;
    // Same caveat as hoverIndex(): equal counts do not imply "no grouping",
    // because single-member groups make them coincide. See messureSize().
    if (count == items.size() && !has_groups)
        return selection;
    auto & sel = items[selection];
    if (group.IsEmpty() ? !sel.group.IsEmpty() : sel.group != group)
        return -1;
    if (selection == 0)
        return 0;
    int                index = 0;
    std::set<wxString> groups;
    for (size_t i = 0; i < selection; ++i) {
        auto &item = items[i];
        // Skip by group
        if (group.IsEmpty()) {
            if (!item.group.IsEmpty()) {
                if (groups.find(item.group) == groups.end())
                    groups.insert(item.group);
                else
                    continue;
            }
        } else {
            if (item.group != group)
                continue;
        }
        ++index;
    }
    return index;
}

void DropDown::messureSize()
{
    if (!need_sync) return;
    textSize = wxSize();
    iconSize = wxSize();
    count = 0;
    wxClientDC dc(GetParent() ? GetParent() : this);
    dc.SetFont(GetFont());
    int suffix_col = 0;
    std::set<wxString> groups;
    for (size_t i = 0; i < items.size(); ++i) {
        auto &item = items[i];
        // Skip by group
        if (group.IsEmpty()) {
            if (!item.group.IsEmpty()) {
                if (groups.find(item.group) == groups.end())
                    groups.insert(item.group);
                else
                    continue;
            }
        } else {
            if (item.group != group)
                continue;
        }
        ++count;
        wxSize size1;
        if (!text_off) {
            auto strip_brand_prefix = [](const wxString &text, const wxString &grp) -> wxString {
                if (grp.EndsWith(' ')) return text;
                wxString prefix = grp.BeforeFirst(' ');
                if (prefix.IsEmpty()) prefix = grp;
                if (text.StartsWith(prefix))
                    return text.substr(prefix.size()).Trim(false);
                return text;
            };
            auto text = group.IsEmpty()
                        ? (item.group.IsEmpty() ? item.text : item.group)
                        : strip_brand_prefix(item.text, group);
            size1 = dc.GetMultiLineTextExtent(text);
            if (group.IsEmpty() && !item.group.IsEmpty())
                size1.x += 5 + arrow_bitmap.GetBmpWidth();
        }
        const bool is_top_level_group = group.IsEmpty() && !item.group.IsEmpty();
        if (!is_top_level_group && item.icon.IsOk()) {
            wxSize size2 = GetBmpSize(item.icon);
            if (size2.x > iconSize.x)
                iconSize = size2;
            if (!align_icon) {
                // Full-row bitmap (icon height >> text height): width = bitmap width only.
                if (size2.y > size1.y * 2)
                    size1.x = size2.x;
                else
                    size1.x += size2.x + (text_off ? 0 : 5);
            }
        }
        if (!is_top_level_group && !item.suffix.IsEmpty()) {
            dc.SetFont(::Label::Body_13);
            suffix_col = std::max(suffix_col, dc.GetTextExtent(item.suffix).GetWidth());
            dc.SetFont(GetFont());
        }
        if (size1.x > textSize.x) textSize = size1;
    }
    if (suffix_col > 0)
        textSize.x += FromDIP(12) + suffix_col + FromDIP(16) + synced_badge_width();
    if (!align_icon) iconSize.x = 0;
    wxSize szContent = textSize;
    if (szContent.x < FromDIP(120))
        szContent.x = FromDIP(120);
    szContent.x += 10 + FromDIP(trailing_padding);
    if (check_bitmap.bmp().IsOk()) {
        auto szBmp = check_bitmap.GetBmpSize();
        szContent.x += szBmp.x + 5;
    }
    if (iconSize.x > 0) szContent.x += iconSize.x + (text_off ? 0 : 5);
    if (iconSize.y > szContent.y) szContent.y = iconSize.y;
    szContent.y += 10;
    if (count > rowLimit(szContent.y)) szContent.x += 6;
    if (GetParent() && group.IsEmpty()) {
        auto x = GetParent()->GetSize().x;
        if (x > 0 && (!use_content_width || x > szContent.x))
            szContent.x = x;
    }
    rowSize = szContent;
    if (limit_max_content_width) {
        // Fixed cap: a cap relative to the control cuts normal names in narrow controls,
        // while very long user preset names still need a limit.
        const int max_w = GetParent()->FromDIP(400);
        if (rowSize.x > max_w) {
            rowSize.x = max_w;
            szContent  = rowSize;
        }
    }
    fit_width = rowSize.x;
    const size_t row_limit = rowLimit(rowSize.y);
    szContent.y *= std::min(row_limit, std::max(count, (size_t) 1));
    szContent.y += count > row_limit ? rowSize.y / 2 : 0;
    wxWindow::SetSize(szContent);
#ifdef __WXGTK__
    // Gtk has a wrapper window for popup widget
    gtk_window_resize (GTK_WINDOW (m_widget), szContent.x, szContent.y);
#endif
    has_groups = !groups.empty();
    if (!groups.empty() && subDropDown == nullptr) {
        subDropDown = new DropDown(items);
        subDropDown->mainDropDown = this;
        subDropDown->check_bitmap      = check_bitmap;
        subDropDown->text_off          = text_off;
        subDropDown->use_content_width       = true;
        subDropDown->limit_max_content_width = true;
        subDropDown->max_visible_rows        = 8;
        subDropDown->Create(GetParent());
        subDropDown->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent &e) {
            e.SetEventObject(this);
            e.SetId(GetId());
            GetEventHandler()->ProcessEvent(e);
        });
#ifdef __WXGTK__
        subDropDown->Bind(wxEVT_IDLE, [this](wxIdleEvent &evt) {
            if (!subDropDown || !subDropDown->IsShown())
                return;
            wxPoint mouse_pos = wxGetMousePosition();
            wxRect sub_rect = subDropDown->GetScreenRect();
            if (!sub_rect.Contains(mouse_pos)) {
                wxPoint local_pt = ScreenToClient(mouse_pos);
                wxMouseEvent mouse_evt(wxEVT_MOTION);
                mouse_evt.SetX(local_pt.x);
                mouse_evt.SetY(local_pt.y);
                wxPostEvent(this, mouse_evt);
                evt.RequestMore();
            }
        });
#endif
    }
    need_sync = false;
}

size_t DropDown::rowLimit(int row_height) const
{
    if (mainDropDown || !GetParent() || row_height <= 0)
        return (size_t) max_visible_rows;
    // Top-level list: show every row that fits on the roomier side of the combo box,
    // keeping space for the half row that hints at scrolling.
    wxRect area = wxDisplay(GetParent()).GetClientArea();
    wxRect anchor = GetParent()->GetScreenRect();
    int room = std::max(anchor.GetTop() - area.GetTop(), area.GetBottom() - anchor.GetBottom());
    room -= 20 + row_height / 2;
    return std::max<size_t>(1, room / row_height);
}

void DropDown::autoPosition()
{
    messureSize();
    wxPoint pos;
    wxSize  off;
    if (mainDropDown) {
        pos = mainDropDown->ClientToScreen(wxPoint(0, 0));
        off = mainDropDown->GetSize();
        pos.x += 6;
        pos.y += mainDropDown->hover_item * mainDropDown->rowSize.y + mainDropDown->offset.y;
        off.x -= 12;
        off.y = 0;
    } else {
        pos = GetParent()->ClientToScreen(wxPoint(0, 0));
        off = GetParent()->GetSize();
        pos.y -= 6;
        off.x = 0;
        off.y += 12;
    }
    wxPoint old = GetPosition();
    wxSize size = GetSize();
    Position(pos, off);
    if (old != GetPosition()) {
        const size_t row_limit = rowLimit(rowSize.y);
        size = rowSize;
        size.y *= std::min(row_limit, count);
        size.y += count > row_limit ? rowSize.y / 2 : 0;
        if (size != GetSize()) {
            wxWindow::SetSize(size);
            offset = wxPoint();
            Position(pos, off);
        }
    }
    fitWidthToDisplay(size);
    if (GetPosition().y > pos.y) {
        // may exceed
        auto drect = wxDisplay(GetParent()).GetClientArea(); // keep clear of panels/taskbars
        if (GetPosition().y + size.y + 10 > drect.GetBottom()) {
            if (use_content_width && count <= rowLimit(rowSize.y)) size.x += 6;
            size.y = drect.GetBottom() - GetPosition().y - 10;
            wxWindow::SetSize(size);
            // Scroll by the visible row, not the raw item index: grouped items fold into one
            // row, so the raw index can pass the last row and scroll the whole list out of view.
            const int row = selectedItem();
            if (row >= 0) {
                if (offset.y + rowSize.y * (row + 1) > size.y)
                    offset.y = size.y - rowSize.y * (row + 1);
                else if (offset.y + rowSize.y * row < 0)
                    offset.y = -rowSize.y * row;
            }
        }
    }
    // Keep at least the last page of rows in view, whatever offset was left from earlier.
    const int min_offset = std::min(0, GetSize().y - rowSize.y * int(count));
    offset.y = std::clamp(offset.y, min_offset, 0);
}

void DropDown::fitWidthToDisplay(wxSize &size)
{
    // The list and its group list sit side by side, and the group list moves to the left only
    // when the left side has room, so the pair can pass the display right edge.
    if (!use_content_width)
        return;
    const wxRect drect = wxDisplay(GetParent()).GetGeometry();
    const int    avail = std::max(drect.GetRight() - GetPosition().x - 10, FromDIP(120));
    const int    width = std::min(fit_width, avail);
    if (width == rowSize.x)
        return;
    rowSize.x = width;
    size.x    = width;
    wxWindow::SetSize(size);
}

void DropDown::mouseDown(wxMouseEvent& event)
{
    // Receivce unexcepted LEFT_DOWN on Mac after OnDismiss
    if (!IsShown())
        return;
    // force calc hover item again
    mouseMove(event);
    pressedDown = true;
    CaptureMouse();
    dragStart   = event.GetPosition();
}

void DropDown::mouseReleased(wxMouseEvent& event)
{
    if (pressedDown) {
        dragStart = wxPoint();
        pressedDown = false;
        if (HasCapture())
            ReleaseMouse();
        if (hover_item < 0)
            return;

        // If the clicked row is a top-level group header, open (or focus) the drill-down
        // submenu instead of dismissing the dropdown. Previously this path only fired via
        // hover in mouseMove — which is flaky for narrow (1-row) groups and unreachable
        // via keyboard/tap. Clicking on the header is the natural UX for a two-level menu.
        int idx = hoverIndex();
        if (idx < -1 && subDropDown) {
            const wxString &target_group = items[-idx - 2].group;
            auto &drop = *subDropDown;
            if (drop.group != target_group) {
                drop.group     = target_group;
                drop.need_sync = true;
                drop.messureSize();
                drop.autoPosition();
                drop.paintNow();
            }
            if (!drop.IsShown())
                drop.Popup(&drop);
            return;
        }

        if (hover_item >= 0 && (subDropDown == nullptr || subDropDown->group.empty())) { // not moved
            sendDropDownEvent();
            if (mainDropDown)
                mainDropDown->hover_item = -1; // To Dismiss mainDropDown
            DismissAndNotify();
        } else if (subDropDown)
            subDropDown->Popup(subDropDown);
    }
}

void DropDown::mouseCaptureLost(wxMouseCaptureLostEvent &event)
{
    wxMouseEvent evt;
    mouseReleased(evt);
}

void DropDown::mouseMove(wxMouseEvent &event)
{
    wxPoint pt  = event.GetPosition();
#ifdef __WXOSX__
    if (mainDropDown) {
        auto size = GetSize();
        if (pt.x < 0 || pt.y < 0 || pt.x >= size.x || pt.y >= size.y) {
            auto diff = GetPosition() - mainDropDown->GetPosition();
            event.SetX(pt.x + diff.x);
            event.SetY(pt.y + diff.y);
            mainDropDown->mouseMove(event);
            return;
        }
    }
#endif
    if (pressedDown) {
        wxPoint pt2 = offset + pt - dragStart;
        wxSize  size = GetSize();
        dragStart    = pt;
        if (pt2.y > 0)
            pt2.y = 0;
        else if (pt2.y + rowSize.y * int(count) < size.y)
            pt2.y = size.y - rowSize.y * int(count);
        if (pt2.y != offset.y) {
            offset = pt2;
            hover_item = -1; // moved
        } else {
            return;
        }
    }
    if (rowSize.y > 0 && (!pressedDown || hover_item >= 0)) {
        int hover = (pt.y - offset.y) / rowSize.y;
        if (hover >= (int) count) hover = -1;
        if (hover == hover_item) return;
        hover_item = hover;
        int index  = hoverIndex();
        if (index < -1 && subDropDown) {
            auto & drop = *subDropDown;
            drop.group  = items[-index - 2].group;
            drop.need_sync = true;
            drop.messureSize();
            drop.autoPosition();
            drop.paintNow();
            if (!drop.IsShown())
                drop.Popup(&drop);
        } else if (index >= 0) {
            if (subDropDown) {
                subDropDown->group.clear();
                if (subDropDown->IsShown())
                    subDropDown->Dismiss();
            }
            SetToolTip(items[index].tip);
        }
    }
    paintNow();
}

void DropDown::mouseWheelMoved(wxMouseEvent &event)
{
    auto delta = event.GetWheelRotation();
    wxSize  size  = GetSize();
    wxPoint pt2   = offset + wxPoint{0, delta};
    if (pt2.y > 0)
        pt2.y = 0;
    else if (pt2.y + rowSize.y * int(count) < size.y)
        pt2.y = size.y - rowSize.y * int(count);
    if (pt2.y != offset.y) {
        offset = pt2;
    } else {
        return;
    }
    int hover = (event.GetPosition().y - offset.y) / rowSize.y;
    if (hover >= (int) count) hover = -1;
    if (hover != hover_item) {
        hover_item = hover;
        if (auto index = hoverIndex(); index >= 0)
            SetToolTip(items[index].tip);
    }
    paintNow();
}

// currently unused events
void DropDown::sendDropDownEvent()
{
    int index = hoverIndex();
    if (index < 0 || (items[index].style & DD_ITEM_STYLE_DISABLED))
        return;
    wxCommandEvent event(wxEVT_COMBOBOX, GetId());
    event.SetEventObject(this);
    event.SetInt(index);
    event.SetString(items[index].text);
    GetEventHandler()->ProcessEvent(event);
}

void DropDown::DismissAll()
{
    if (mainDropDown) {
        mainDropDown->DismissAll();
        return;
    }
    // Ordinary Dismiss() deliberately keeps the main menu alive while its
    // submenu is open. Owner changes must close both, regardless of the mouse.
    if (subDropDown && subDropDown->IsShown())
        subDropDown->PopupWindow::Dismiss();
    if (IsShown())
        DismissAndNotify();
}

void DropDown::DismissOnOwnerChange()
{
    DismissAll();
}

void DropDown::Dismiss()
{
    if (subDropDown && subDropDown->IsShown())
        return;
    PopupWindow::Dismiss();
}

void DropDown::OnDismiss()
{
    if (mainDropDown) {

        const wxPoint& mouse_pos = wxGetMousePosition();
        if (!mainDropDown->GetScreenRect().Contains(mouse_pos))
            mainDropDown->DismissAndNotify();
        else
#ifdef __WIN32__
            SetActiveWindow(mainDropDown->GetHandle());
#else
            ;
#endif
        return;
    }
    if (subDropDown && subDropDown->IsShown())
        return;
    dismissTime = boost::posix_time::microsec_clock::universal_time();
    hover_item  = -1;
    wxCommandEvent e(EVT_DISMISS);
    GetEventHandler()->ProcessEvent(e);
}
