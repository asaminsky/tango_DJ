/*
 * Playback Time Limit Plugin for Audacious
 * Copyright 2026 audacious-playback-limit contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Marks tracks with a playback limit.  The limits are stored in Audacious'
 * configuration (keyed by track URI) and survive plugin and player restarts.
 */

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <typeinfo>
#include <unordered_map>
#include <vector>

#include <glib.h>

#include <libaudcore/audstrings.h>
#include <libaudcore/drct.h>
#include <libaudcore/i18n.h>
#include <libaudcore/interface.h>
#include <libaudcore/mainloop.h>
#include <libaudcore/playlist.h>
#include <libaudcore/plugin.h>
#include <libaudcore/preferences.h>
#include <libaudcore/runtime.h>
#include <libaudcore/tuple.h>

#ifdef USE_QT
#include <QApplication>
#include <QCoreApplication>
#include <QModelIndex>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QTreeView>
#include <QWidget>
#endif

#ifndef EXPORT
#define EXPORT __attribute__ ((visibility ("default")))
#endif

namespace {

constexpr const char * kConfig = "playback_limit";
constexpr const char * kMarksKey = "marks";
constexpr const char * kStopKey = "stop_at_limit";
constexpr const char * kDurationKeys[] = {"duration1", "duration2",
                                         "duration3"};
constexpr int kDurationCount = 3;
constexpr int kMaxDurationSeconds = 3600;
constexpr int kDefaultDurations[kDurationCount] = {30, 45, 60};
constexpr int kNextCheckMs = 300;

/* Qt PlaylistModel columns in Audacious 4.3.1.  Column 0 is the hidden
 * "playing" column, so these are one more than the PlaylistModel enum. */
#ifdef USE_QT
constexpr int kQtColumnCount = 18;
constexpr int kQtTitleColumn = 2;
constexpr int kQtLengthColumn = 10;
constexpr int kQtPathColumn = 11;
constexpr int kQtFilenameColumn = 12;
#endif

struct Mark
{
    int limit_ms = 0;
    std::string display_key;
};

/* Keyed by URI. */
std::unordered_map<std::string, Mark> marks;

/* Keyed by "display path\x1fname" for the Qt playlist delegate. */
std::unordered_map<std::string, int> display_limits;

String menu_labels[kDurationCount];
bool menu_registered = false;
int menu_durations[kDurationCount] = {0, 0, 0};

std::string current_uri;
int current_position = -1;
int current_limit_ms = 0;
bool current_triggered = false;
int last_time_ms = -1;

bool next_check_pending = false;
std::string next_check_uri;
int next_check_position = -1;
int next_check_limit_ms = 0;
int64_t next_check_at_ms = 0;

QueuedFunc playback_timer;
QueuedFunc ui_timer;

const char about[] =
    N_("Playback Time Limit Plugin for Audacious\n\n"
       "Limits the playback time of selected tracks.  Right-click tracks in\n"
       "the playlist and use Services to set or reset their limit.  Marked\n"
       "tracks are shown with their shortened length.");

int duration_seconds (int index)
{
    int value = aud_get_int (kConfig, kDurationKeys[index]);

    if (value < 1)
        value = kDefaultDurations[index];
    else if (value > kMaxDurationSeconds)
        value = kMaxDurationSeconds;

    return value;
}

std::string encode_base64 (const std::string & value)
{
    if (value.empty ())
        return std::string ();

    gchar * encoded = g_base64_encode ((const guchar *) value.data (),
                                       value.size ());
    std::string result = encoded ? encoded : "";
    g_free (encoded);
    return result;
}

std::string decode_base64 (const std::string & value)
{
    if (value.empty ())
        return std::string ();

    gsize length = 0;
    guchar * decoded = g_base64_decode (value.c_str (), & length);
    std::string result;

    if (decoded)
    {
        result.assign ((const char *) decoded, length);
        g_free (decoded);
    }

    return result;
}

std::string make_display_key (const Tuple & tuple)
{
    String path = tuple.get_str (Tuple::Path);
    String name = tuple.get_str (Tuple::Basename);
    if (! name)
        name = tuple.get_str (Tuple::Title);

    if (! path && ! name)
        return std::string ();

    std::string key;
    if (path)
        key.append ((const char *) path);
    key.push_back ('\x1f');
    if (name)
        key.append ((const char *) name);

    return key;
}

void rebuild_display_limits ()
{
    display_limits.clear ();

    for (const auto & item : marks)
    {
        if (! item.second.display_key.empty ())
            display_limits[item.second.display_key] = item.second.limit_ms;
    }
}

void save_marks ()
{
    std::string data;

    for (const auto & item : marks)
    {
        data += encode_base64 (item.first);
        data.push_back (',');
        data += std::to_string (item.second.limit_ms);
        data.push_back (',');
        data += encode_base64 (item.second.display_key);
        data.push_back (';');
    }

    aud_set_str (kConfig, kMarksKey, data.c_str ());
}

void load_marks ()
{
    marks.clear ();
    display_limits.clear ();

    String saved = aud_get_str (kConfig, kMarksKey);
    if (! saved)
        return;

    const char * cursor = saved;
    while (cursor && * cursor)
    {
        const char * end = std::strchr (cursor, ';');
        if (! end)
            end = cursor + std::strlen (cursor);

        std::string record (cursor, end - cursor);
        std::size_t first = record.find (',');
        std::size_t second = (first == std::string::npos)
                                 ? std::string::npos
                                 : record.find (',', first + 1);

        if (first != std::string::npos && second != std::string::npos)
        {
            std::string uri = decode_base64 (record.substr (0, first));
            const std::string limit_text =
                record.substr (first + 1, second - first - 1);
            std::string key =
                decode_base64 (record.substr (second + 1));

            char * limit_end = nullptr;
            long limit = std::strtol (limit_text.c_str (), & limit_end, 10);

            if (! uri.empty () && limit > 0 && limit <= 24 * 3600 * 1000 &&
                limit_end && * limit_end == '\0')
            {
                Mark mark;
                mark.limit_ms = (int) limit;
                mark.display_key = std::move (key);
                marks[std::move (uri)] = std::move (mark);
            }
        }

        cursor = (* end) ? end + 1 : end;
    }

    rebuild_display_limits ();
}

Index<int> target_rows (const Playlist & playlist)
{
    Index<int> rows;

    for (int row = 0; row < playlist.n_entries (); row ++)
    {
        if (playlist.entry_selected (row))
            rows.append (row);
    }

    if (! rows.len ())
    {
        int focus = playlist.get_focus ();
        if (focus >= 0 && focus < playlist.n_entries ())
            rows.append (focus);
    }

    return rows;
}

static void repaint_qt_views ();

void apply_limit (int limit_ms)
{
    if (limit_ms <= 0)
        return;

    Playlist playlist = Playlist::active_playlist ();
    if (! playlist.exists ())
        return;

    Index<int> rows = target_rows (playlist);
    bool changed = false;

    for (int row : rows)
    {
        String uri = playlist.entry_filename (row);
        if (! uri)
            continue;

        Tuple tuple = playlist.entry_tuple (row, Playlist::Wait);
        int length = tuple.get_int (Tuple::Length);

        // A limit which is not shorter than the track has no effect.  Drop an
        // old mark rather than leaving a shorter limit behind.
        if (length > 0 && limit_ms >= length)
        {
            std::string uri_string = (const char *) uri;
            if (marks.erase (uri_string))
                changed = true;
            continue;
        }

        Mark mark;
        mark.limit_ms = limit_ms;
        mark.display_key = make_display_key (tuple);
        marks[(const char *) uri] = std::move (mark);
        changed = true;
    }

    if (changed)
    {
        rebuild_display_limits ();
        save_marks ();
        repaint_qt_views ();
    }
}

void reset_limit ()
{
    Playlist playlist = Playlist::active_playlist ();
    if (! playlist.exists ())
        return;

    Index<int> rows = target_rows (playlist);
    bool changed = false;

    for (int row : rows)
    {
        String uri = playlist.entry_filename (row);
        if (! uri)
            continue;

        if (marks.erase ((const char *) uri))
            changed = true;
    }

    if (changed)
    {
        rebuild_display_limits ();
        save_marks ();
        repaint_qt_views ();
    }
}

void clear_all_limits ()
{
    if (marks.empty ())
        return;

    marks.clear ();
    display_limits.clear ();
    save_marks ();
    repaint_qt_views ();
}

void menu_limit_1 () { apply_limit (duration_seconds (0) * 1000); }
void menu_limit_2 () { apply_limit (duration_seconds (1) * 1000); }
void menu_limit_3 () { apply_limit (duration_seconds (2) * 1000); }
void menu_reset () { reset_limit (); }

void remove_menu ()
{
    if (! menu_registered)
        return;

    aud_plugin_menu_remove (AudMenuID::Playlist, menu_limit_1);
    aud_plugin_menu_remove (AudMenuID::Playlist, menu_limit_2);
    aud_plugin_menu_remove (AudMenuID::Playlist, menu_limit_3);
    aud_plugin_menu_remove (AudMenuID::Playlist, menu_reset);
    menu_registered = false;
}

void add_menu ()
{
    for (int i = 0; i < kDurationCount; i ++)
    {
        menu_durations[i] = duration_seconds (i);
        menu_labels[i] = String (str_printf (_("Playback limit: %d s"),
                                             menu_durations[i]));
    }

    aud_plugin_menu_add (AudMenuID::Playlist, menu_limit_1,
                        (const char *) menu_labels[0], nullptr);
    aud_plugin_menu_add (AudMenuID::Playlist, menu_limit_2,
                        (const char *) menu_labels[1], nullptr);
    aud_plugin_menu_add (AudMenuID::Playlist, menu_limit_3,
                        (const char *) menu_labels[2], nullptr);
    aud_plugin_menu_add (AudMenuID::Playlist, menu_reset,
                        _("Reset playback limit"), nullptr);
    menu_registered = true;
}

void refresh_menu ()
{
    if (! menu_registered)
    {
        add_menu ();
        return;
    }

    for (int i = 0; i < kDurationCount; i ++)
    {
        if (duration_seconds (i) != menu_durations[i])
        {
            remove_menu ();
            add_menu ();
            return;
        }
    }
}

void next_or_stop ()
{
    int before_position = aud_drct_get_position ();
    std::string before_uri = current_uri;

    aud_drct_pl_next ();

    int after_position = aud_drct_get_position ();
    String after_uri_string = aud_drct_get_filename ();
    std::string after_uri = after_uri_string ? (const char *) after_uri_string
                                             : "";

    // Usually the next entry is selected synchronously.  If not (end of the
    // playlist, or repeat of a single entry), check again shortly.
    if (after_position == before_position && after_uri == before_uri)
    {
        next_check_pending = true;
        next_check_uri = before_uri;
        next_check_position = before_position;
        next_check_limit_ms = current_limit_ms;
        next_check_at_ms = g_get_monotonic_time () / 1000 + kNextCheckMs;
    }
}

void stop_after_limit ()
{
    Playlist playlist = Playlist::playing_playlist ();
    bool repeat = aud_get_bool ("repeat");

    aud_drct_stop ();

    if (playlist.exists ())
    {
        // Mirror Audacious' "Stop After This Song" behavior: remember the
        // position, then advance silently so that Play resumes at the next
        // track.
        playlist.set_position (playlist.get_position ());
        if (! playlist.next_song (repeat))
            playlist.set_position (-1);
    }
}

void monitor_playback ()
{
    if (! aud_drct_get_playing ())
    {
        current_uri.clear ();
        current_position = -1;
        current_limit_ms = 0;
        current_triggered = false;
        last_time_ms = -1;
        next_check_pending = false;
        return;
    }

    String uri_string = aud_drct_get_filename ();
    if (! uri_string)
        return;

    std::string uri = (const char *) uri_string;
    int position = aud_drct_get_position ();
    auto mark = marks.find (uri);
    int limit = (mark != marks.end ()) ? mark->second.limit_ms : 0;

    if (position != current_position || uri != current_uri)
    {
        current_position = position;
        current_uri = uri;
        current_triggered = false;
        last_time_ms = -1;
        next_check_pending = false;
    }

    if (limit != current_limit_ms)
    {
        current_limit_ms = limit;
        current_triggered = false;
        next_check_pending = false;
    }

    int time = aud_drct_get_time ();
    if (last_time_ms >= 0 && time + 1000 < last_time_ms)
        current_triggered = false; // restart or backward seek
    last_time_ms = time;

    if (next_check_pending)
    {
        if (g_get_monotonic_time () / 1000 < next_check_at_ms)
            return;

        next_check_pending = false;

        int check_position = aud_drct_get_position ();
        String check_uri_string = aud_drct_get_filename ();
        std::string check_uri =
            check_uri_string ? (const char *) check_uri_string : "";

        if (check_position == next_check_position &&
            check_uri == next_check_uri)
        {
            if (aud_drct_get_time () < next_check_limit_ms)
                current_triggered = false; // repeated/restarted same track
            else
                aud_drct_stop (); // no next entry
        }

        return;
    }

    if (! limit || aud_drct_get_paused ())
        return;

    if (! current_triggered && time >= limit)
    {
        current_triggered = true;

        if (aud_get_bool (kConfig, kStopKey))
            stop_after_limit ();
        else
            next_or_stop ();
    }
}

#ifdef USE_QT

class LimitDelegate : public QStyledItemDelegate
{
public:
    explicit LimitDelegate (QObject * parent) : QStyledItemDelegate (parent) {}

    void paint (QPainter * painter, const QStyleOptionViewItem & option,
                const QModelIndex & index) const override
    {
        if (index.column () == kQtLengthColumn)
        {
            std::string key = display_key_for_index (index);
            auto mark = display_limits.find (key);

            if (! key.empty () && mark != display_limits.end ())
            {
                QStyleOptionViewItem opt (option);
                initStyleOption (& opt, index);

                StringBuf time = str_format_time (mark->second);
                opt.text = QString::fromUtf8 ((const char *) time) +
                           QStringLiteral (" *");
                opt.font.setItalic (true);

                QStyle * style = opt.widget ? opt.widget->style ()
                                            : QApplication::style ();
                style->drawControl (QStyle::CE_ItemViewItem, & opt, painter,
                                    opt.widget);
                return;
            }
        }

        QStyledItemDelegate::paint (painter, option, index);
    }

private:
    static std::string display_key_for_index (const QModelIndex & index)
    {
        QAbstractItemModel * model =
            const_cast<QAbstractItemModel *> (index.model ());
        if (! model || index.column () < 0)
            return std::string ();

        QModelIndex path_index =
            model->index (index.row (), kQtPathColumn, index.parent ());
        QModelIndex name_index =
            model->index (index.row (), kQtFilenameColumn, index.parent ());
        QModelIndex title_index =
            model->index (index.row (), kQtTitleColumn, index.parent ());

        QString path = model->data (path_index, Qt::DisplayRole).toString ();
        QString name = model->data (name_index, Qt::DisplayRole).toString ();
        if (name.isEmpty ())
            name = model->data (title_index, Qt::DisplayRole).toString ();

        if (path.isEmpty () && name.isEmpty ())
            return std::string ();

        QByteArray path_utf8 = path.toUtf8 ();
        QByteArray name_utf8 = name.toUtf8 ();

        std::string key;
        key.append (path_utf8.constData (), path_utf8.size ());
        key.push_back ('\x1f');
        key.append (name_utf8.constData (), name_utf8.size ());
        return key;
    }
};

bool is_playlist_view (QTreeView * view)
{
    if (! view || ! view->model ())
        return false;

    // The stock Qt playlist model has 17 columns plus the hidden playing
    // indicator column.
    return view->model ()->columnCount () == kQtColumnCount &&
           view->selectionMode () == QAbstractItemView::ExtendedSelection &&
           view->dragDropMode () == QAbstractItemView::DragDrop;
}

void ensure_qt_integration ()
{
    if (! qobject_cast<QApplication *> (QCoreApplication::instance ()))
        return;

    for (QWidget * widget : QApplication::allWidgets ())
    {
        QTreeView * view = qobject_cast<QTreeView *> (widget);
        if (! is_playlist_view (view))
            continue;

        QAbstractItemDelegate * delegate = view->itemDelegate ();
        if (dynamic_cast<LimitDelegate *> (delegate))
            continue;

        // Do not replace another plugin's custom delegate.
        if (delegate && typeid (* delegate) != typeid (QStyledItemDelegate))
            continue;

        view->setItemDelegate (new LimitDelegate (view));
    }
}

void repaint_qt_views ()
{
    if (! qobject_cast<QApplication *> (QCoreApplication::instance ()))
        return;

    for (QWidget * widget : QApplication::allWidgets ())
    {
        QTreeView * view = qobject_cast<QTreeView *> (widget);
        if (is_playlist_view (view))
            view->viewport ()->update ();
    }
}

void uninstall_qt_integration ()
{
    if (! qobject_cast<QApplication *> (QCoreApplication::instance ()))
        return;

    for (QWidget * widget : QApplication::allWidgets ())
    {
        QTreeView * view = qobject_cast<QTreeView *> (widget);
        if (! is_playlist_view (view))
            continue;

        QAbstractItemDelegate * delegate = view->itemDelegate ();
        if (! dynamic_cast<LimitDelegate *> (delegate))
            continue;

        view->setItemDelegate (new QStyledItemDelegate (view));
        delete delegate;
        view->viewport ()->update ();
    }
}

#else

void ensure_qt_integration () {}
void repaint_qt_views () {}
void uninstall_qt_integration () {}

#endif

void ui_tick ()
{
    refresh_menu ();
    ensure_qt_integration ();
}

const char * const defaults[] = {
    "duration1", "30",
    "duration2", "45",
    "duration3", "60",
    "stop_at_limit", "TRUE",
    "marks", "",
    nullptr
};

const PreferencesWidget widgets[] = {
    WidgetLabel (N_("<b>Playlist limit choices</b>")),
    WidgetSpin (N_("Choice 1:"),
        WidgetInt ("playback_limit", "duration1"),
        {1, 3600, 1, N_("seconds")}),
    WidgetSpin (N_("Choice 2:"),
        WidgetInt ("playback_limit", "duration2"),
        {1, 3600, 1, N_("seconds")}),
    WidgetSpin (N_("Choice 3:"),
        WidgetInt ("playback_limit", "duration3"),
        {1, 3600, 1, N_("seconds")}),
    WidgetCheck (N_("Stop playback at the limit (otherwise continue with the next track)"),
        WidgetBool ("playback_limit", "stop_at_limit")),
    WidgetLabel (N_("Right-click tracks in the playlist and use\n"
                    "Services → Playback limit: <seconds>.\n"
                    "Use Services → Reset playback limit to unmark.\n"
                    "In the Qt interface, limited tracks show their shortened\n"
                    "length with an asterisk, e.g. 0:30 *.")),
    WidgetButton (N_("Clear all limits"), {clear_all_limits})
};

const PluginPreferences prefs = {{widgets}};

} // namespace

class PlaybackLimit : public GeneralPlugin
{
public:
    static constexpr PluginInfo info = {
        N_("Playback Time Limit"),
        PACKAGE,
        about,
        & prefs
    };

    constexpr PlaybackLimit () : GeneralPlugin (info, true) {}

    bool init ();
    void cleanup ();
};

EXPORT PlaybackLimit aud_plugin_instance;

bool PlaybackLimit::init ()
{
    aud_config_set_defaults (kConfig, defaults);
    load_marks ();

    current_uri.clear ();
    current_position = -1;
    current_limit_ms = 0;
    current_triggered = false;
    last_time_ms = -1;
    next_check_pending = false;
    next_check_uri.clear ();
    next_check_position = -1;
    next_check_limit_ms = 0;
    next_check_at_ms = 0;

    add_menu ();
    ensure_qt_integration ();

    playback_timer.start (50, monitor_playback);
    ui_timer.start (500, ui_tick);

    return true;
}

void PlaybackLimit::cleanup ()
{
    playback_timer.stop ();
    ui_timer.stop ();

    uninstall_qt_integration ();
    remove_menu ();

    marks.clear ();
    display_limits.clear ();
    current_uri.clear ();
    next_check_uri.clear ();
}
