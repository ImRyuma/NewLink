#include "panel.h"

#include "chroma_key.h"
#include "shared.h"

#include <android/bitmap.h>
#include <android/log.h>
#include <arpa/inet.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <initializer_list>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "NewLink", __VA_ARGS__)

namespace {

int64_t NowNs() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

// Texts shown by the panel, English and French (picked from the headset's language).
struct Strings {
  const char *choose_pc, *list_hint, *searching, *searching_hint, *last_used, *available, *steamvr_open, *connect,
      *connecting_to, *waiting_for, *waiting_hint, *other_pc, *connected_to, *change_pc, *home_title, *steamvr,
      *steamvr_desc, *start_steamvr, *starting, *steamvr_waiting, *steamvr_failed, *desktop, *desktop_desc, *soon,
      *menu_hint_home, *picture, *per_eye, *bitrate, *decoding, *per_frame, *resume, *menu_hint, *footer /* "NewLink <version>" */,
      *show_desktop, *opening_desktop, *desktop_failed, *desktop_steamvr, *desktop_update,
      *quit_desktop, *join_steamvr, *back_home, *steamvr_connecting, *screen_n,
      *pair_title, *pair_hint, *pair_wrong,
      *key_escape, *key_enter, *key_shift, *key_caps,
      // SteamVR menu settings
      *picture_sound, *sharpness, *colors, *pc_sound, *microphone, *auto_, *off, *low, *medium, *high, *max,
      *natural, *vivid, *saturated, *on, *muted, *sharpness_runtime, *mic_unused, *saved_hint, *dimming, *dimming_note,
      *library, *library_title, *library_waiting, *library_empty, *game_starting, *game_failed, *quit_game,
      *settings, *library_settings, *render_res, *render_note, *bitrate_note, *library_saved, *back_library,
      *library_desc, *beta, *big_screen, *leave_big_screen, *recenter,
      *usb_cable, *remote_connecting, *remote_hint,
      *link_title, *link_mode, *link_now, *link_none, *choose, *chosen, *back,
      *address, *address_title, *address_hint, *call_unreachable, *call_unreachable_lan, *call_refused, *pair_hint_away,
      *passthrough, *around, *around_note, *virtual_room, *real_room,
      *performance_on, *performance_off, *images, *latency, *lat_parts[5] /* as perf::Latency */, *lost, *app, *headset, *encoder,
      *game, *target,
      *key, *key_note, *key_color, *green, *blue, *magenta, *black, *hue, *tolerance, *tolerance_note;
  const char *link_names[5], *link_notes[5];   // by nlc::Link, 0: automatic
  const char *update, *update_notes[9];               // by UpdateState (control.h)
};
const Strings kEn = {
    "Choose your PC",
    "PCs on this network with NewLink open. If yours is missing, open NewLink on it.",
    "Looking for PCs…",
    "Open NewLink on your PC, on the same network as the headset.",
    "Last used", "Available", "SteamVR open", "Connect",
    "Connecting to %s…", "Waiting for %s",
    "Open NewLink on this PC: the headset connects as soon as it hears it.",
    "Choose another PC", "Connected to %s", "Change PC",
    "What do you want to start?", "SteamVR",
    "Your VR games and apps. NewLink starts SteamVR on the PC if it is not open yet.",
    "Start SteamVR", "Starting SteamVR…", "SteamVR is open, waiting for its picture…",
    "The PC could not start SteamVR.",
    "Desktop", "Your PC screen on a big virtual screen, used with the controller.", "Coming soon",
    "During a game, hold the menu button of the left controller to open the NewLink menu.",
    "Picture", "%d px per eye", "Bitrate", "Decoding", "per picture", "Resume",
    "Hold the menu button of the left controller to open this menu. A short press closes it.",
    "NewLink %s",
    "Show the desktop", "Opening the desktop…", "The PC could not open the desktop.",
    "Close SteamVR on the PC to use the desktop.", "Update NewLink on the PC to use the desktop.",
    "Leave the desktop",
    "Join SteamVR", "Back to home", "Waiting for SteamVR's picture from %s…", "Screen %d",
    "Pair with %s",
    "Type this code in NewLink on %s. It is asked only once: the headset then connects to this PC by itself.",
    "Wrong code. Type the code shown above.",
    "Esc", "Enter", "Shift", "Caps",
    "Picture and sound", "Post-Sharpening", "Colours", "PC sound", "Microphone", "Auto", "Off", "Low", "Medium", "High",
    "Max", "Natural", "Vivid", "Saturated", "On", "Muted",
    "The headset already does it.", "The PC does not use it.",
    "Kept on this headset. Auto follows the settings of NewLink on the PC.",
    "Local dimming", "Deeper blacks; may glow around bright objects.",
    "Open the Library", "Library",
    "Pick a game. It starts on %s, without SteamVR.",
    "No game in the Library yet: add your OpenXR games in NewLink on the PC, Library tab.",
    "Starting the game on the PC…", "The PC could not start this game.", "Quit the game",
    "Settings", "Library settings", "Render resolution", "Per eye. Sharper when higher, heavier for the PC.",
    "Fewer blocks when higher; needs a strong Wi-Fi link.",
    "Saved on the PC. Used by the next game you start.", "Back to the Library",
    "Your OpenXR games, started on the PC without SteamVR.", "Beta", "Big screen", "Leave big screen", "Recenter",
    "Turn on USB tethering",
    "Calling %s over the Internet…", "This PC is not on this network. It must be on, with NewLink open and remote access turned on.",
    "Connection to the PC", "Connection: %s", "Now: %s", "Not connected", "Choose", "Chosen", "Back",
    "Enter an address", "PC at an address",
    "For a PC elsewhere, yours or a friend's. Its address is in NewLink on that PC: Settings > General, Remote access.",
    "No answer. On that PC, NewLink must be open and remote access turned on and ready.",
    "No answer. On that PC, open NewLink, then Settings > General, Remote access: turn it on if it shows no address, and choose Allow for Windows Firewall.",
    "That PC did not accept. Try again, and check that NewLink is up to date on it.",
    "Give this code to the person at that PC: a window of NewLink asks for it there. Only once: the headset then finds this PC by itself.",
    "Passthrough", "Around you", "Around NewLink's menus in VR and the desktop on the big screen.", "Virtual room", "Real room",
    "Performance overlay: on", "Performance overlay: off", "Pictures/s", "Latency",
    {"Game + SteamVR", "Encoding", "Network", "Decoding", "Display"}, "Lost", "Headset app", "Headset", "Encoder", "Game", "Target",
    "Chroma key", "In a game: the real room in place of one colour.", "Key colour", "Green", "Blue", "Magenta", "Black",
    "Hue", "Tolerance", "Higher: more shades of the colour vanish.",
    {"Automatic", "USB cable", "Hotspot", "Wi-Fi", "Internet"},
    {"The best one there is: a cable, then the network the headset is on, then the Internet.",
     "A cable to the PC, with USB tethering turned on (button below).",
     "The PC's own Wi-Fi, without a router: turn it on in NewLink on the PC, Settings > General.",
     "Your router's network, at home.",
     "From elsewhere: turn on remote access in NewLink on the PC, Settings > General."},
    "Update",
    {"",
     "Update available: %s.",
     "Receiving version %s…",
     "Receiving version %s…",
     "Confirm in the headset's window. NewLink then closes: open it again from your apps. No window? Install NewLink.apk from the PC by hand.",
     "Allow NewLink to install apps in the settings (unknown apps), then press Update again. Otherwise, install NewLink.apk from the PC by hand.",
     "The update did not arrive. Try again while nothing is streaming.",
     "The update was not installed. Try again, or install NewLink.apk from the PC by hand.",
     "Version %s is signed with another key: uninstall NewLink from this headset, then install NewLink.apk from the PC by hand."},
};
const Strings kFr = {
    "Choisis ton PC",
    "Les PC de ce réseau où NewLink est ouvert. Si le tien n'apparaît pas, ouvre NewLink dessus.",
    "Recherche des PC…",
    "Ouvre NewLink sur ton PC, sur le même réseau que le casque.",
    "Dernier utilisé", "Disponible", "SteamVR ouvert", "Se connecter",
    "Connexion à %s…", "En attente de %s",
    "Ouvre NewLink sur ce PC : le casque se connecte dès qu'il l'entend.",
    "Choisir un autre PC", "Connecté à %s", "Changer de PC",
    "Que veux-tu lancer ?", "SteamVR",
    "Tes jeux et applis VR. NewLink démarre SteamVR sur le PC s'il n'est pas déjà ouvert.",
    "Lancer SteamVR", "Démarrage de SteamVR…", "SteamVR est ouvert, en attente de l'image…",
    "Le PC n'a pas pu lancer SteamVR.",
    "Bureau", "Ton écran de PC sur un grand écran virtuel, piloté avec la manette.",
    "Bientôt disponible",
    "Pendant un jeu, maintiens le bouton menu de la manette gauche pour ouvrir le menu NewLink.",
    "Image", "%d px par œil", "Débit", "Décodage", "par image", "Reprendre",
    "Maintiens le bouton menu de la manette gauche pour ouvrir ce menu. Un appui court le ferme.",
    "NewLink %s",
    "Afficher le bureau", "Ouverture du bureau…", "Le PC n'a pas pu ouvrir le bureau.",
    "Ferme SteamVR sur le PC pour utiliser le bureau.", "Mets à jour NewLink sur le PC pour utiliser le bureau.",
    "Quitter le bureau",
    "Rejoindre SteamVR", "Retour à l'accueil", "En attente de l'image de SteamVR depuis %s…", "Écran %d",
    "Appairer avec %s",
    "Tape ce code dans NewLink sur %s. Il n'est demandé qu'une fois : le casque se connecte ensuite tout seul à ce PC.",
    "Code incorrect. Tape le code affiché ci-dessus.",
    "Échap", "Entrée", "Maj", "Verr. Maj",
    "Image et son", "Post-Sharpening", "Couleurs", "Son du PC", "Micro", "Auto", "Aucune", "Faible", "Moyenne", "Forte",
    "Max", "Naturelles", "Vives", "Saturées", "Activé", "Coupé",
    "Le casque s'en charge déjà.", "Le PC ne l'utilise pas.",
    "Gardé sur ce casque. Auto suit les réglages de NewLink sur le PC.",
    "Local dimming", "Noirs plus profonds ; léger halo autour des objets clairs.",
    "Ouvrir la Bibliothèque", "Bibliothèque",
    "Choisis un jeu. Il se lance sur %s, sans SteamVR.",
    "Aucun jeu dans la Bibliothèque : ajoute tes jeux OpenXR dans NewLink sur le PC, onglet Bibliothèque.",
    "Lancement du jeu sur le PC…", "Le PC n'a pas pu lancer ce jeu.", "Quitter le jeu",
    "Paramètres", "Paramètres de la Bibliothèque", "Résolution de rendu",
    "Par œil. Plus net quand plus haut, plus lourd pour le PC.",
    "Moins de blocs quand plus haut ; demande un bon Wi-Fi.",
    "Enregistré sur le PC. Utilisé par le prochain jeu lancé.", "Retour à la Bibliothèque",
    "Tes jeux OpenXR, lancés sur le PC sans SteamVR.", "Bêta", "Grand écran", "Quitter le grand écran", "Recentrer",
    "Activer « Partage via USB »",
    "Appel de %s par Internet…", "Ce PC n'est pas sur ce réseau. Il doit être allumé, avec NewLink ouvert et l'accès à distance activé.",
    "Connexion au PC", "Connexion : %s", "En ce moment : %s", "Pas connecté", "Choisir", "Choisi", "Retour",
    "Saisir une adresse", "PC à une adresse",
    "Pour un PC ailleurs, le tien ou celui d'un ami. Son adresse est dans NewLink sur ce PC : Paramètres > Général, Accès à distance.",
    "Pas de réponse. Sur ce PC, NewLink doit être ouvert et l'accès à distance activé et prêt.",
    "Pas de réponse. Sur ce PC, ouvre NewLink, puis Paramètres > Général, Accès à distance : active-le s'il n'affiche pas d'adresse, et choisis Autoriser pour le pare-feu Windows.",
    "Ce PC n'a pas accepté. Réessaie, et vérifie que NewLink y est à jour.",
    "Donne ce code à la personne devant ce PC : une fenêtre de NewLink le lui demande. Une seule fois : le casque retrouve ensuite ce PC tout seul.",
    "Passthrough", "Autour de toi", "Autour des menus de NewLink en VR et du bureau sur grand écran.", "Pièce virtuelle", "Pièce réelle",
    "Overlay de performance : activé", "Overlay de performance : éteint", "Images/s", "Latence",
    {"Jeu + SteamVR", "Encodage", "Réseau", "Décodage", "Affichage"}, "Perdues", "Appli casque", "Casque", "Encodeur", "Jeu", "Débit visé",
    "Chroma key", "En jeu : la pièce réelle à la place d'une couleur.", "Couleur à remplacer", "Vert", "Bleu", "Magenta", "Noir",
    "Teinte", "Tolérance", "Plus haute : plus de nuances de la couleur disparaissent.",
    {"Automatique", "Câble USB", "Hotspot", "Wi-Fi", "Internet"},
    {"La meilleure disponible : un câble, puis le réseau du casque, puis Internet.",
     "Un câble vers le PC, avec « Partage via USB » activé (bouton ci-dessous).",
     "Le Wi-Fi créé par le PC, sans routeur : active-le dans NewLink sur le PC, Paramètres > Général.",
     "Le réseau de ton routeur, à la maison.",
     "Depuis ailleurs : active l'accès à distance dans NewLink sur le PC, Paramètres > Général."},
    "Mettre à jour",
    {"",
     "Mise à jour disponible : %s.",
     "Réception de la version %s…",
     "Réception de la version %s…",
     "Confirme dans la fenêtre du casque. NewLink se ferme ensuite : rouvre-le depuis tes applis. Pas de fenêtre ? Installe NewLink.apk depuis le PC à la main.",
     "Autorise NewLink à installer des applis dans les paramètres (applis inconnues), puis appuie encore sur Mettre à jour. Sinon, installe NewLink.apk depuis le PC à la main.",
     "La mise à jour n'est pas arrivée. Réessaie quand rien n'est en cours de streaming.",
     "La mise à jour n'a pas été installée. Réessaie, ou installe NewLink.apk depuis le PC à la main.",
     "La version %s est signée avec une autre clé : désinstalle NewLink de ce casque, puis installe NewLink.apk depuis le PC à la main."},
};

std::string Format(const char* f, const std::string& a) {
  char b[256];
  std::snprintf(b, sizeof b, f, a.c_str());
  return b;
}

// Colours (ARGB, sRGB): the PC app's Dark theme, app/ui/app.css (:root[data-theme="dark"]). Near-black, dim
// ribbons, faint glass with a lighter top edge, blue-to-violet accent.
constexpr uint32_t kText = 0xFFE6E8F5, kDim = 0x99E6E8F5, kFaint = 0x61E6E8F5, kOnAccent = 0xFFFFFFFF,
                   kAccent = 0xFF7088FF, kAccent2 = 0xFF9D7BF0, kGrad0 = 0xFF5F78F0, kGrad1 = 0xFF8F6AE6,
                   kGrad0Hover = 0xFF7A90FF, kGrad1Hover = 0xFFA585F0, kWarn = 0xFFE6B84D, kBg1 = 0xFF020205,
                   kBg2 = 0xFF07061A, kRib1 = 0x1C2A86, kRib2 = 0x3B1F78, kRib3 = 0x0B4A4E /* RGB only */,
                   kSurface = 0x09FFFFFF, kSurfaceHover = 0x12FFFFFF, kGlass3 = 0x24FFFFFF, kEdge = 0x1AFFFFFF,
                   kEdgeSoft = 0x0EFFFFFF;
// Layout: margins and type scale.
constexpr float L = 56, R = Panel::kWidth - 56.0f, W = R - L;
constexpr float kTitle = 34, kBody = 21, kSmall = 18;
constexpr int kLogo = 84;   // header logo, panel pixels (the image has a margin around the links)

const char* kVs = R"(#version 300 es
out vec2 uv;
void main() {
  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  uv = vec2(p.x, 1.0 - p.y);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
})";
// The texture is sRGB (decoded when sampled) and premultiplied, like the swapchain the quad layer reads.
const char* kFs = R"(#version 300 es
precision highp float;   // mediump drew the drifting light in small blocks
uniform sampler2D tex;
uniform vec2 cursor;   // texture pixels, negative: no cursor
uniform float time;    // seconds, wrapped every 60 s
in vec2 uv;
out vec4 color;
const vec3 kRib1 = vec3(0.012, 0.023, 0.238), kRib2 = vec3(0.044, 0.014, 0.188), kRib3 = vec3(0.003, 0.069, 0.076);
float band(float x, float centre, float width) { float k = (x - centre) / width; return exp(-k * k); }
void main() {
  vec4 c = texture(tex, uv);
  // Slow light drifting over the backdrop's ribbons, on the dark background only so the text stays as it is. Every
  // speed is a whole multiple of 2 pi / 60 s: the wrap of time is unseen.
  float t = time * 0.10471976, s = uv.y + 0.25 * (uv.x - 0.5);   // along the ribbons' -14 degree slant
  vec3 glow = mix(kRib1, kRib2, 0.5 + 0.5 * sin(t + 3.0 * uv.x)) * band(s, 0.28 + 0.10 * sin(t + 2.0 * uv.x), 0.14)
            + mix(kRib2, kRib3, 0.5 + 0.5 * sin(2.0 * t - 2.0 * uv.x)) * band(s, 0.62 + 0.10 * sin(2.0 * t + 1.0 - 3.0 * uv.x), 0.12)
            + kRib3 * band(s, 0.95 + 0.08 * sin(3.0 * t + 2.0 + uv.x), 0.12);
  float dark = 1.0 - smoothstep(0.03, 0.15, max(c.r, max(c.g, c.b)));
  c.rgb += glow * (0.2 + 0.07 * sin(t)) * dark * c.a;
  if (cursor.x >= 0.0) {
    float d = length(uv * vec2(1280.0, 800.0) - cursor);
    float dot_a = 1.0 - smoothstep(7.0, 9.0, d);
    float ring_a = (1.0 - smoothstep(9.0, 12.0, d)) * 0.55;
    c = vec4(0.0, 0.0, 0.0, ring_a) + c * (1.0 - ring_a);
    c = vec4(vec3(dot_a), dot_a) + c * (1.0 - dot_a);
  }
  color = c;
})";

GLuint Compile(GLenum type, const char* src) {
  GLuint s = glCreateShader(type);
  glShaderSource(s, 1, &src, nullptr);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[1024];
    glGetShaderInfoLog(s, sizeof log, nullptr, log);
    LOGE("panel shader: %s", log);
  }
  return s;
}

}  // namespace

bool Panel::Init(JNIEnv* env, jobject activity) {
  env_ = env;
  auto global = [&](jobject o) {
    jobject g = o ? env->NewGlobalRef(o) : nullptr;
    if (o) env->DeleteLocalRef(o);
    return g;
  };
  jclass bmp = env->FindClass("android/graphics/Bitmap");
  jclass cfg = env->FindClass("android/graphics/Bitmap$Config");
  {
    jclass f = env->FindClass("android/graphics/BitmapFactory");
    if (f) decode_ = env->GetStaticMethodID(f, "decodeByteArray", "([BII)Landroid/graphics/Bitmap;");
    if (bmp) scale_ = env->GetStaticMethodID(bmp, "createScaledBitmap", "(Landroid/graphics/Bitmap;IIZ)Landroid/graphics/Bitmap;");
    factory_ = f ? static_cast<jclass>(env->NewGlobalRef(f)) : nullptr;
    bitmap_class_ = bmp ? static_cast<jclass>(env->NewGlobalRef(bmp)) : nullptr;
    if (f) env->DeleteLocalRef(f);
    if (env->ExceptionCheck()) env->ExceptionClear();
  }
  jclass canvas = env->FindClass("android/graphics/Canvas");
  jclass paint = env->FindClass("android/graphics/Paint");
  jclass style = env->FindClass("android/graphics/Paint$Style");
  jclass face = env->FindClass("android/graphics/Typeface");
  jclass gradient = env->FindClass("android/graphics/LinearGradient");
  jclass tile = env->FindClass("android/graphics/Shader$TileMode");
  if (!bmp || !cfg || !canvas || !paint || !style || !face || !gradient || !tile) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    LOGE("panel: android.graphics classes not found");
    return false;
  }
  jobject argb = env->GetStaticObjectField(cfg, env->GetStaticFieldID(cfg, "ARGB_8888", "Landroid/graphics/Bitmap$Config;"));
  bitmap_ = global(env->CallStaticObjectMethod(
      bmp, env->GetStaticMethodID(bmp, "createBitmap", "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;"),
      kWidth, kHeight, argb));
  env->DeleteLocalRef(argb);
  canvas_ = global(env->NewObject(canvas, env->GetMethodID(canvas, "<init>", "(Landroid/graphics/Bitmap;)V"), bitmap_));
  paint_ = global(env->NewObject(paint, env->GetMethodID(paint, "<init>", "(I)V"), 1 /* ANTI_ALIAS_FLAG */));
  jmethodID create = env->GetStaticMethodID(face, "create", "(Ljava/lang/String;I)Landroid/graphics/Typeface;");
  jstring fam = env->NewStringUTF("sans-serif");
  normal_ = global(env->CallStaticObjectMethod(face, create, fam, 0));
  env->DeleteLocalRef(fam);
  fam = env->NewStringUTF("sans-serif-medium");
  bold_ = global(env->CallStaticObjectMethod(face, create, fam, 0));
  env->DeleteLocalRef(fam);
  fill_ = global(env->GetStaticObjectField(style, env->GetStaticFieldID(style, "FILL", "Landroid/graphics/Paint$Style;")));
  stroke_ = global(env->GetStaticObjectField(style, env->GetStaticFieldID(style, "STROKE", "Landroid/graphics/Paint$Style;")));
  clamp_ = global(env->GetStaticObjectField(tile, env->GetStaticFieldID(tile, "CLAMP", "Landroid/graphics/Shader$TileMode;")));
  gradient_class_ = static_cast<jclass>(env->NewGlobalRef(gradient));
  gradient_ctor_ = env->GetMethodID(gradient, "<init>", "(FFFFIILandroid/graphics/Shader$TileMode;)V");
  erase_ = env->GetMethodID(bmp, "eraseColor", "(I)V");
  draw_round_rect_ = env->GetMethodID(canvas, "drawRoundRect", "(FFFFFFLandroid/graphics/Paint;)V");
  draw_circle_ = env->GetMethodID(canvas, "drawCircle", "(FFFLandroid/graphics/Paint;)V");
  draw_lines_ = env->GetMethodID(canvas, "drawLines", "([FLandroid/graphics/Paint;)V");
  draw_text_ = env->GetMethodID(canvas, "drawText", "(Ljava/lang/String;FFLandroid/graphics/Paint;)V");
  set_color_ = env->GetMethodID(paint, "setColor", "(I)V");
  set_text_size_ = env->GetMethodID(paint, "setTextSize", "(F)V");
  set_typeface_ = env->GetMethodID(paint, "setTypeface", "(Landroid/graphics/Typeface;)Landroid/graphics/Typeface;");
  set_style_ = env->GetMethodID(paint, "setStyle", "(Landroid/graphics/Paint$Style;)V");
  set_stroke_width_ = env->GetMethodID(paint, "setStrokeWidth", "(F)V");
  set_shader_ = env->GetMethodID(paint, "setShader", "(Landroid/graphics/Shader;)Landroid/graphics/Shader;");
  measure_ = env->GetMethodID(paint, "measureText", "(Ljava/lang/String;)F");
  draw_bitmap_ = env->GetMethodID(canvas, "drawBitmap", "(Landroid/graphics/Bitmap;FFLandroid/graphics/Paint;)V");
  // The logo (@drawable/logo, assets/icon-256.png), scaled once to the header's size. Without it the header shows
  // the name alone.
  if (activity) {
    jclass act = env->GetObjectClass(activity);
    jobject res = env->CallObjectMethod(activity, env->GetMethodID(act, "getResources", "()Landroid/content/res/Resources;"));
    jobject pkg = env->CallObjectMethod(activity, env->GetMethodID(act, "getPackageName", "()Ljava/lang/String;"));
    jclass resc = env->FindClass("android/content/res/Resources");
    jclass factory = env->FindClass("android/graphics/BitmapFactory");
    if (res && pkg && resc && factory && !env->ExceptionCheck()) {
      jstring name = env->NewStringUTF("logo"), type = env->NewStringUTF("drawable");
      jint id = env->CallIntMethod(res, env->GetMethodID(resc, "getIdentifier",
                                   "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)I"), name, type, pkg);
      if (id && !env->ExceptionCheck()) {
        jobject full = env->CallStaticObjectMethod(factory, env->GetStaticMethodID(factory, "decodeResource",
                           "(Landroid/content/res/Resources;I)Landroid/graphics/Bitmap;"), res, id);
        if (full && !env->ExceptionCheck()) {
          logo_ = global(env->CallStaticObjectMethod(bmp, env->GetStaticMethodID(bmp, "createScaledBitmap",
                             "(Landroid/graphics/Bitmap;IIZ)Landroid/graphics/Bitmap;"), full, kLogo, kLogo, JNI_TRUE));
          env->DeleteLocalRef(full);
        }
      }
      env->DeleteLocalRef(name);
      env->DeleteLocalRef(type);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (!logo_) LOGE("panel: logo not found");
    for (jobject o : {static_cast<jobject>(act), res, pkg, static_cast<jobject>(resc), static_cast<jobject>(factory)})
      if (o) env->DeleteLocalRef(o);
  }
  // Language: java.util.Locale.getDefault().getLanguage()
  jclass loc = env->FindClass("java/util/Locale");
  if (loc) {
    jobject l = env->CallStaticObjectMethod(loc, env->GetStaticMethodID(loc, "getDefault", "()Ljava/util/Locale;"));
    auto lang = static_cast<jstring>(env->CallObjectMethod(l, env->GetMethodID(loc, "getLanguage", "()Ljava/lang/String;")));
    if (lang) {
      const char* c = env->GetStringUTFChars(lang, nullptr);
      french_ = c && std::strcmp(c, "fr") == 0;
      env->ReleaseStringUTFChars(lang, c);
      env->DeleteLocalRef(lang);
    }
    env->DeleteLocalRef(l);
    env->DeleteLocalRef(loc);
  }
  for (jclass c : {bmp, cfg, canvas, paint, style, face, gradient, tile}) env->DeleteLocalRef(c);
  if (env->ExceptionCheck() || !bitmap_ || !canvas_ || !paint_ || !draw_text_ || !measure_ || !gradient_ctor_ ||
      !set_shader_ || !draw_circle_ || !draw_lines_ || !clamp_) {
    env->ExceptionClear();
    LOGE("panel: Canvas setup failed");
    return false;
  }
  BuildBackdrop();

  glGenTextures(1, &tex_);
  glBindTexture(GL_TEXTURE_2D, tex_);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_SRGB8_ALPHA8, kWidth, kHeight);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  program_ = glCreateProgram();
  glAttachShader(program_, Compile(GL_VERTEX_SHADER, kVs));
  glAttachShader(program_, Compile(GL_FRAGMENT_SHADER, kFs));
  glLinkProgram(program_);
  GLint ok = 0;
  glGetProgramiv(program_, GL_LINK_STATUS, &ok);
  glGenVertexArrays(1, &vao_);
  return ok != 0;
}

void Panel::Shutdown() {
  if (!env_) return;
  for (jobject* o : {&bitmap_, &canvas_, &paint_, &normal_, &bold_, &fill_, &stroke_, &clamp_, &logo_, &backdrop_})
    if (*o) { env_->DeleteGlobalRef(*o); *o = nullptr; }
  if (gradient_class_) { env_->DeleteGlobalRef(gradient_class_); gradient_class_ = nullptr; }
  for (auto& c : covers_) env_->DeleteGlobalRef(c.second.bitmap);
  covers_.clear();
  for (jclass* c : {&factory_, &bitmap_class_})
    if (*c) { env_->DeleteGlobalRef(*c); *c = nullptr; }
  env_ = nullptr;
}

// ------------------------------------------------------------------ painting

void Panel::Clear() { env_->CallVoidMethod(bitmap_, erase_, 0); }

void Panel::Rect(float x, float y, float w, float h, float r, uint32_t argb, float stroke) {
  env_->CallVoidMethod(paint_, set_color_, jint(argb));
  env_->CallVoidMethod(paint_, set_style_, stroke > 0 ? stroke_ : fill_);
  if (stroke > 0) {
    env_->CallVoidMethod(paint_, set_stroke_width_, stroke);
    x += stroke / 2; y += stroke / 2; w -= stroke; h -= stroke;   // stroke inside the box
  }
  env_->CallVoidMethod(canvas_, draw_round_rect_, x, y, x + w, y + h, r, r, paint_);
  env_->CallVoidMethod(paint_, set_style_, fill_);
}

void Panel::Gradient(float x, float y, float w, float h, float r, uint32_t c0, uint32_t c1, bool horizontal,
                     float stroke) {
  if (stroke > 0) { x += stroke / 2; y += stroke / 2; w -= stroke; h -= stroke; }   // stroke inside the box
  jobject g = env_->NewObject(gradient_class_, gradient_ctor_, x, y, horizontal ? x + w : x, horizontal ? y : y + h,
                              jint(c0), jint(c1), clamp_);
  env_->CallVoidMethod(paint_, set_color_, jint(0xFFFFFFFF));   // the shader's colours, not tinted
  jobject old = env_->CallObjectMethod(paint_, set_shader_, g);
  if (old) env_->DeleteLocalRef(old);
  env_->CallVoidMethod(paint_, set_style_, stroke > 0 ? stroke_ : fill_);
  if (stroke > 0) env_->CallVoidMethod(paint_, set_stroke_width_, stroke);
  env_->CallVoidMethod(canvas_, draw_round_rect_, x, y, x + w, y + h, r, r, paint_);
  env_->CallVoidMethod(paint_, set_style_, fill_);
  old = env_->CallObjectMethod(paint_, set_shader_, nullptr);
  if (old) env_->DeleteLocalRef(old);
  env_->DeleteLocalRef(g);
}

void Panel::Circle(float cx, float cy, float r, uint32_t argb) {
  env_->CallVoidMethod(paint_, set_color_, jint(argb));
  env_->CallVoidMethod(paint_, set_style_, fill_);
  env_->CallVoidMethod(canvas_, draw_circle_, cx, cy, r, paint_);
}

float Panel::Measure(const std::string& s, float size, bool bold) {
  env_->CallVoidMethod(paint_, set_text_size_, size);
  jobject old = env_->CallObjectMethod(paint_, set_typeface_, bold ? bold_ : normal_);
  if (old) env_->DeleteLocalRef(old);
  jstring js = env_->NewStringUTF(s.c_str());
  float w = env_->CallFloatMethod(paint_, measure_, js);
  env_->DeleteLocalRef(js);
  return w;
}

float Panel::Text(const std::string& text, float x, float y, float size, uint32_t argb, bool bold, int align,
                  float max_w) {
  std::string s = text;
  float w = Measure(s, size, bold);
  if (max_w > 0 && w > max_w) {   // cut on a character boundary and add an ellipsis
    while (!s.empty() && (w = Measure(s + "…", size, bold)) > max_w) {
      size_t n = s.size() - 1;
      while (n > 0 && (uint8_t(s[n]) & 0xC0) == 0x80) n--;
      s.resize(n);
    }
    s += "…";
  }
  float left = align == 1 ? x - w / 2 : align == 2 ? x - w : x;
  env_->CallVoidMethod(paint_, set_color_, jint(argb));
  jstring js = env_->NewStringUTF(s.c_str());
  env_->CallVoidMethod(canvas_, draw_text_, js, left, y, paint_);
  env_->DeleteLocalRef(js);
  return w;
}

int Panel::Wrap(const std::string& s, float x, float y, float size, float line_h, float max_w, uint32_t argb) {
  std::string line;
  int lines = 0;
  size_t i = 0;
  while (i <= s.size()) {
    size_t j = s.find(' ', i);
    if (j == std::string::npos) j = s.size();
    std::string word = s.substr(i, j - i);
    std::string next = line.empty() ? word : line + " " + word;
    if (!line.empty() && Measure(next, size, false) > max_w) {
      Text(line, x, y + lines++ * line_h, size, argb);
      line = word;
    } else {
      line = next;
    }
    i = j + 1;
  }
  if (!line.empty()) Text(line, x, y + lines++ * line_h, size, argb);
  return lines;
}

// The 3D view's backdrop, painted once (blurring is slow on the CPU): the PC app's Dark background, a night
// gradient and three soft diagonal ribbons (app.css, .ambient). Kept as a shader that Background() paints with.
void Panel::BuildBackdrop() {
  JNIEnv* env = env_;
  jclass cfg = env->FindClass("android/graphics/Bitmap$Config"), canvas = env->FindClass("android/graphics/Canvas"),
         paint = env->FindClass("android/graphics/Paint"), blur = env->FindClass("android/graphics/BlurMaskFilter"),
         blur_kind = env->FindClass("android/graphics/BlurMaskFilter$Blur"),
         shader = env->FindClass("android/graphics/BitmapShader");
  if (!cfg || !canvas || !paint || !blur || !blur_kind || !shader || !bitmap_class_) {
    env->ExceptionClear();
    LOGE("panel: no backdrop, android.graphics classes not found");
    for (jclass c : {cfg, canvas, paint, blur, blur_kind, shader}) if (c) env->DeleteLocalRef(c);
    return;
  }
  jobject argb = env->GetStaticObjectField(cfg, env->GetStaticFieldID(cfg, "ARGB_8888", "Landroid/graphics/Bitmap$Config;"));
  jobject bmp = env->CallStaticObjectMethod(bitmap_class_, env->GetStaticMethodID(bitmap_class_, "createBitmap",
                    "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;"), kWidth, kHeight, argb);
  jobject cv = env->NewObject(canvas, env->GetMethodID(canvas, "<init>", "(Landroid/graphics/Bitmap;)V"), bmp);
  jobject p = env->NewObject(paint, env->GetMethodID(paint, "<init>", "(I)V"), 1 /* ANTI_ALIAS_FLAG */);
  jmethodID multi = env->GetMethodID(gradient_class_, "<init>", "(FFFF[I[FLandroid/graphics/Shader$TileMode;)V");
  // A gradient through `colors` (evenly spaced) on the paint, then a rounded rectangle with it.
  auto fill = [&](float x0, float y0, float x1, float y1, std::initializer_list<jint> colors, float l, float t,
                  float r, float b, float radius) {
    jintArray arr = env->NewIntArray(jsize(colors.size()));
    env->SetIntArrayRegion(arr, 0, jsize(colors.size()), colors.begin());
    jobject g = env->NewObject(gradient_class_, multi, x0, y0, x1, y1, arr, nullptr, clamp_);
    jobject old = env->CallObjectMethod(p, set_shader_, g);
    if (old) env->DeleteLocalRef(old);
    env->CallVoidMethod(cv, draw_round_rect_, l, t, r, b, radius, radius, p);
    env->DeleteLocalRef(g);
    env->DeleteLocalRef(arr);
  };
  auto rib = [](uint32_t rgb, int alpha) { return jint(uint32_t(alpha) << 24 | rgb); };
  if (bmp && cv && p && multi && !env->ExceptionCheck()) {
    // body: linear-gradient(160deg, --bg-2, --bg-1 55%)
    fill(437, -159, 843, 959, {jint(kBg2), jint(kBg1), jint(kBg1)}, 0, 0, kWidth, kHeight, 0);
    // Ribbons rotated by -14 degrees, blurred: transparent, colour, colour, transparent (the Dark theme's opacity,
    // .32 of .85, .7 and .6).
    jobject mf = env->NewObject(blur, env->GetMethodID(blur, "<init>", "(FLandroid/graphics/BlurMaskFilter$Blur;)V"), 48.0f,
                                env->GetStaticObjectField(blur_kind, env->GetStaticFieldID(blur_kind, "NORMAL",
                                                          "Landroid/graphics/BlurMaskFilter$Blur;")));
    jobject old = env->CallObjectMethod(p, env->GetMethodID(paint, "setMaskFilter",
                      "(Landroid/graphics/MaskFilter;)Landroid/graphics/MaskFilter;"), mf);
    if (old) env->DeleteLocalRef(old);
    env->CallIntMethod(cv, env->GetMethodID(canvas, "save", "()I"));
    env->CallVoidMethod(cv, env->GetMethodID(canvas, "rotate", "(FFF)V"), -14.0f, kWidth / 2.0f, kHeight / 2.0f);
    const float l = -0.3f * kWidth, r = 1.3f * kWidth;
    struct { float top, h; uint32_t a, b; int alpha; } ribbons[] = {
        {48, 272, kRib1, kRib2, 0x45}, {352, 208, kRib2, kRib3, 0x39}, {624, 320, kRib3, kRib1, 0x31}};
    for (auto& k : ribbons)
      fill(l, 0, r, 0, {rib(k.a, 0), rib(k.a, k.alpha), rib(k.b, k.alpha), rib(k.b, 0)}, l, k.top, r, k.top + k.h,
           k.h / 2);
    env->CallVoidMethod(cv, env->GetMethodID(canvas, "restore", "()V"));
    if (mf) env->DeleteLocalRef(mf);
    jobject sh = env->NewObject(shader, env->GetMethodID(shader, "<init>",
                     "(Landroid/graphics/Bitmap;Landroid/graphics/Shader$TileMode;Landroid/graphics/Shader$TileMode;)V"),
                     bmp, clamp_, clamp_);
    if (sh && !env->ExceptionCheck()) backdrop_ = env->NewGlobalRef(sh);
    if (sh) env->DeleteLocalRef(sh);
  }
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (!backdrop_) LOGE("panel: backdrop not painted");
  for (jobject o : {argb, bmp, cv, p}) if (o) env->DeleteLocalRef(o);
  for (jclass c : {cfg, canvas, paint, blur, blur_kind, shader}) env->DeleteLocalRef(c);
}

// ------------------------------------------------------------------ building blocks

void Panel::Background() {
  // A rounded card (in the floating window too: it is see-through around it), the Dark theme's background and
  // ribbons, a lighter top edge.
  // Opaque: the game or SteamVR's dashboard behind would make the text hard to read.
  if (backdrop_) {
    env_->CallVoidMethod(paint_, set_color_, jint(0xFFFFFFFF));
    jobject old = env_->CallObjectMethod(paint_, set_shader_, backdrop_);
    if (old) env_->DeleteLocalRef(old);
    env_->CallVoidMethod(canvas_, draw_round_rect_, 0.0f, 0.0f, float(kWidth), float(kHeight), 36.0f, 36.0f, paint_);
    old = env_->CallObjectMethod(paint_, set_shader_, nullptr);
    if (old) env_->DeleteLocalRef(old);
  } else {
    Gradient(0, 0, kWidth, kHeight, 36, kBg2, kBg1);
  }
  Gradient(0, 0, kWidth, kHeight, 36, 0x33FFFFFF, 0x0FFFFFFF, false, 2);
}

// Glass: a translucent fill and a fine border, brighter at the top (app.css, .glass).
void Panel::Glass(float x, float y, float w, float h, float r, uint32_t fill) {
  Rect(x, y, w, h, r, fill);
  Gradient(x, y, w, h, r, kEdge, kEdgeSoft, false, 1.5f);
}

void Panel::Header(const std::string& title) {
  // NewLink's logo (two links), then the title.
  float x = L;
  if (logo_) {
    env_->CallVoidMethod(paint_, set_color_, jint(0xFFFFFFFF));
    env_->CallVoidMethod(canvas_, draw_bitmap_, logo_, L - 12, 26.0f, paint_);
    x += kLogo - 6;
  }
  Text(title, x, 80, kTitle, kText, true, 0, W * 0.55f);
}

void Panel::ConnectionChip(const std::string& pc, float right) {
  const float size = kSmall + 1;
  const float tw = std::min(Measure(pc, size, true), 420.0f);
  const float w = tw + 64, h = 44, x = right - w, y = 46;
  Rect(x, y, w, h, h / 2, kSurfaceHover);   // the PC app's .pill, with its lit .led
  Circle(x + 24, y + h / 2, 11, 0x407088FF);
  Circle(x + 24, y + h / 2, 6, kAccent);
  Text(pc, x + 42, y + h / 2 + size * 0.36f, size, kText, true, 0, 420);
}

void Panel::Footer() {
  const Strings& t = french_ ? kFr : kEn;
  Text(Format(t.footer, kAppVersionName), L, kHeight - 26.0f, 16, kFaint);
  // Under every screen, between their own bottom buttons.
  if ((model_.features & nlc::kFeatPassthrough) && !passthrough_open_)
    ButtonAt(kWidth / 2 - 140, 744, 280, 44, t.passthrough, {PanelAction::kPassthroughPage, {}}, false);
}

void Panel::ButtonAt(int x, int y, int w, int h, const std::string& label, PanelAction a, bool primary, bool enabled) {
  bool hover = enabled && hover_ == int(buttons_.size());
  const float r = h / 2.0f;
  if (!enabled) {
    Rect(x, y, w, h, r, kSurface);
  } else if (primary) {
    Gradient(x, y, w, h, r, hover ? kGrad0Hover : kGrad0, hover ? kGrad1Hover : kGrad1, true);
  } else {
    Rect(x, y, w, h, r, hover ? kGlass3 : kSurfaceHover);
  }
  float size = h >= 60 ? 22 : 20;
  Text(label, x + w / 2.0f, y + h / 2.0f + size * 0.36f, size, !enabled ? kFaint : primary ? kOnAccent : kText, true,
       1, w - 32);
  buttons_.push_back({x, y, w, h, a, enabled});
}

jobject Panel::CoverBitmap(const Control::Snapshot::Game& g, int w, int h) {
  if (!g.cover || !factory_ || !decode_ || !scale_) return nullptr;
  auto it = covers_.find(g.id);
  if (it != covers_.end() && it->second.jpeg == g.cover.get()) return it->second.bitmap;
  if (it != covers_.end()) { env_->DeleteGlobalRef(it->second.bitmap); covers_.erase(it); }
  jbyteArray arr = env_->NewByteArray(jsize(g.cover->size()));
  env_->SetByteArrayRegion(arr, 0, jsize(g.cover->size()), reinterpret_cast<const jbyte*>(g.cover->data()));
  jobject full = env_->CallStaticObjectMethod(factory_, decode_, arr, 0, jsize(g.cover->size()));
  env_->DeleteLocalRef(arr);
  jobject small = full && !env_->ExceptionCheck() ? env_->CallStaticObjectMethod(bitmap_class_, scale_, full, w, h, JNI_TRUE) : nullptr;
  if (full) env_->DeleteLocalRef(full);
  if (env_->ExceptionCheck()) { env_->ExceptionClear(); small = nullptr; }
  if (!small) { LOGE("panel: cover of game %u not decoded", g.id); return nullptr; }
  jobject keep = env_->NewGlobalRef(small);
  env_->DeleteLocalRef(small);
  covers_[g.id] = {g.cover.get(), keep};
  return keep;
}

void Panel::CoverAt(int x, int y, int w, int h, const Control::Snapshot::Game& g, PanelAction a, bool enabled) {
  const bool hover = enabled && hover_ == int(buttons_.size());
  if (hover) Rect(x - 6, y - 6, w + 12, h + 12, 18, kAccent);   // a frame around the one pointed at
  if (jobject b = CoverBitmap(g, w, h)) {
    env_->CallVoidMethod(paint_, set_color_, jint(enabled ? 0xFFFFFFFF : 0x66FFFFFF));
    env_->CallVoidMethod(canvas_, draw_bitmap_, b, float(x), float(y), paint_);
  } else {
    Rect(x, y, w, h, 14, hover ? kSurfaceHover : 0x1FFFFFFF);
    Text("?", x + w / 2.0f, y + h / 2.0f + 30, 84, kDim, true, 1);
  }
  Text(g.name, x + w / 2.0f, y + h + 30, kSmall, enabled ? kText : kFaint, true, 1, w + 40);
  buttons_.push_back({x, y, w, h + 40, a, enabled});
}

void Panel::Choices(int x, int y, int w, int h, const std::vector<std::string>& labels, int selected,
                    const std::vector<PanelAction>& actions, bool enabled) {
  // A track holding the choices; the selected one is filled with the accent.
  Glass(x, y, w, h, h / 2.0f, kSurface);
  const int n = int(labels.size());
  const float cw = float(w - 8) / n;
  for (int i = 0; i < n; i++) {
    const float cx = x + 4 + i * cw;
    const bool hover = enabled && hover_ == int(buttons_.size());
    if (i == selected) {
      if (enabled) Gradient(cx, y + 4, cw, h - 8, (h - 8) / 2.0f, kGrad0, kGrad1, true);
      else Rect(cx, y + 4, cw, h - 8, (h - 8) / 2.0f, 0x26FFFFFF);
    } else if (hover) {
      Rect(cx, y + 4, cw, h - 8, (h - 8) / 2.0f, kSurfaceHover);
    }
    const uint32_t color = !enabled ? kFaint : i == selected ? kOnAccent : kText;
    Text(labels[size_t(i)], cx + cw / 2, y + h / 2.0f + 19 * 0.36f, 19, color, i == selected, 1, cw - 16);
    buttons_.push_back({int(cx), y, int(cw), h, actions[size_t(i)], enabled && i != selected});
  }
}

void Panel::Upload(int w, int h) {
  void* px = nullptr;
  AndroidBitmapInfo info;
  if (AndroidBitmap_getInfo(env_, bitmap_, &info) != 0 || AndroidBitmap_lockPixels(env_, bitmap_, &px) != 0) return;
  glBindTexture(GL_TEXTURE_2D, tex_);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, int(info.stride / 4));
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  AndroidBitmap_unlockPixels(env_, bitmap_);
}

// ------------------------------------------------------------------ screens

void Panel::PaintKeyboard(int y) {
  const Strings& t = french_ ? kFr : kEn;
  Gradient(0, float(y), kWidth, kKeyboard, 24, 0xF207061A, 0xF2020205);
  Gradient(0, float(y), kWidth, kKeyboard, 24, kEdge, kEdgeSoft, false, 1.5f);
  const float unit = (kWidth - 42) / Keyboard::kUnits;
  for (const auto& k : keyboard_.Caps(french_)) {
    std::string label;
    switch (k.key) {
      case nlp::kKeyEscape: label = t.key_escape; break;
      case nlp::kKeyBackspace: label = "⌫"; break;
      case nlp::kKeyTab: label = "Tab"; break;
      case nlp::kKeyEnter: label = t.key_enter; break;
      case nlp::kKeyLeft: label = "←"; break;
      case nlp::kKeyUp: label = "↑"; break;
      case nlp::kKeyRight: label = "→"; break;
      case nlp::kKeyDown: label = "↓"; break;
      case Keyboard::kModifier | nlp::kKeyShift: label = t.key_shift; break;
      case Keyboard::kModifier | nlp::kKeyCtrl: label = "Ctrl"; break;
      case Keyboard::kModifier | nlp::kKeyAlt: label = "Alt"; break;
      case Keyboard::kModifier | nlp::kKeyWin: label = "Win"; break;
      case Keyboard::kCapsLock: label = t.key_caps; break;
      case Keyboard::kAccents: label = "é{€"; break;
      default:   // a character, as UTF-8
        if (k.key < 0x80) label = char(k.key);
        else if (k.key < 0x800) label = {char(0xC0 | k.key >> 6), char(0x80 | (k.key & 0x3F))};
        else label = {char(0xE0 | k.key >> 12), char(0x80 | (k.key >> 6 & 0x3F)), char(0x80 | (k.key & 0x3F))};
    }
    PanelAction a{PanelAction::kKey, {}};
    a.key.key = k.key;
    const int x0 = 24 + int(k.x * unit), x1 = 24 + int((k.x + k.w) * unit) - 6;
    ButtonAt(x0, y + 11 + k.row * 58, x1 - x0, 52, label, a, k.lit);
  }
}

// The menu over a SteamVR game: what the stream does, the headset's picture and sound settings, back to the game.
// The PC's name and how it is reached: "PC · USB cable".
std::string Panel::PcAndLink() {
  const auto& c = model_.ctl;
  std::string s = c.connected ? c.connected_name : c.last_name;
  if (c.link > 0 && c.link < 5) s += std::string(" · ") + (french_ ? kFr : kEn).link_names[c.link];
  return s;
}

void Panel::LinkButton(int x, int y, int w, int h) {
  const Strings& t = french_ ? kFr : kEn;
  ButtonAt(x, y, w, h, Format(t.link_mode, t.link_names[model_.ctl.link_mode]), {PanelAction::kLinkPage, {}}, false);
}

void Panel::PaintLink() {
  const Strings& t = french_ ? kFr : kEn;
  const auto& c = model_.ctl;
  Header(t.link_title);
  Text(Format(t.link_now, c.link > 0 && c.link < 5 ? t.link_names[c.link] : t.link_none), L, 148, kBody, kDim, false, 0, W);
  for (int i = 0; i < 5; i++) {
    const float y = 172 + i * 100.0f;
    const bool on = i == c.link_mode;
    if (on) {
      Gradient(L, y, W, 88, 24, 0x337088FF, 0x149D7BF0, true);
      Gradient(L, y, W, 88, 24, kEdge, kEdgeSoft, false, 1.5f);
    } else {
      Glass(L, y, W, 88, 24, kSurface);
    }
    Text(t.link_names[i], L + 28, y + 38, 24, kText, true);
    Text(t.link_notes[i], L + 28, y + 68, kSmall, kDim, false, 0, W - 270);
    PanelAction a{PanelAction::kLinkMode, {}};
    a.value = i;
    ButtonAt(int(R) - 212, int(y) + 16, 188, 56, on ? t.chosen : t.choose, a, on, !on);
  }
  ButtonAt(int(L), 696, 220, 52, t.back, {PanelAction::kLinkPage, {}}, false);
  if (model_.window && model_.usb_sharing) ButtonAt(int(R) - 420, 696, 420, 52, t.usb_cable, {PanelAction::kUsbSharing, {}}, false);
  Footer();
}

void Panel::PaintPassthrough() {
  const Strings& t = french_ ? kFr : kEn;
  const MenuSettings& s = model_.settings;
  Header(t.passthrough);
  const int rh = 70, ch = 46, step = 76, cx = int(L + 420), cw = int(R - L - 440);
  float y = 150;
  auto row = [&](const char* name, const char* note) {
    Glass(L, y, W, rh, 20, 0x0AFFFFFF);
    Text(name, L + 24, y + (note ? 28 : 42), 21, kText, true);
    if (note) Wrap(note, L + 24, y + 47, 15, 17, 380, kDim);
  };
  auto action = [](int MenuSettings::*setting, int value) {
    PanelAction a{PanelAction::kSetting, {}};
    a.value = value;
    a.setting = setting;
    return a;
  };
  // One choice per value of a setting; ends the row.
  auto choices = [&](const std::vector<std::string>& labels, const std::vector<int>& values, int MenuSettings::*setting,
                     bool enabled = true) {
    std::vector<PanelAction> acts;
    int sel = -1;
    for (int v : values) {
      if (v == s.*setting) sel = int(acts.size());
      acts.push_back(action(setting, v));
    }
    Choices(cx, int(y) + (rh - ch) / 2, cw, ch, labels, sel, acts, enabled);
    y += step;
  };
  row(t.around, t.around_note);
  choices({t.virtual_room, t.real_room}, {0, 1}, &MenuSettings::passthrough);
  row(t.key, t.key_note);
  choices({t.off, t.on}, {0, 1}, &MenuSettings::key);
  row(t.key_color, nullptr);
  {
    const ChromaKey k = ChromaKey::Make(s.key_color, s.key_tolerance);
    uint32_t argb = s.key ? 0xFF : 0x40;
    for (float c : k.rgb) argb = argb << 8 | uint32_t(c * 255 + 0.5f);
    Circle(cx - 40, y + rh / 2, 15, 0x66FFFFFF);
    Circle(cx - 40, y + rh / 2, 13, argb);
  }
  choices({t.green, t.blue, t.magenta, t.black}, {120, 240, 300, ChromaKey::kBlack}, &MenuSettings::key_color, s.key);
  row(t.hue, nullptr);
  Slider(cx, int(y) + (rh - ch) / 2, cw, ch, std::max(0, s.key_color), 0, 345, 15, action(&MenuSettings::key_color, 0),
         s.key_color < 0 ? "–" : std::to_string(s.key_color) + "°", s.key);
  y += step;
  row(t.tolerance, t.tolerance_note);
  Slider(cx, int(y) + (rh - ch) / 2, cw, ch, s.key_tolerance, 5, 100, 5, action(&MenuSettings::key_tolerance, 0),
         std::to_string(s.key_tolerance) + " %", s.key);
  y += step;
  ButtonAt(int(L), 696, 220, 52, t.back, {PanelAction::kPassthroughPage, {}}, false);
  Footer();
}

void Panel::Sparkline(float x, float y, float w, float h, const std::vector<float>& values, float top) {
  if (values.size() < 2 || top <= 0) return;
  const float step = w / (perf::History::kSeconds - 1);
  const auto at = [&](size_t i) { return y + h - h * std::clamp(values[i] / top, 0.0f, 1.0f); };
  float px = x + w - step * float(values.size() - 1);   // now is on the right
  std::vector<jfloat> lines;
  for (size_t i = 1; i < values.size(); i++, px += step) lines.insert(lines.end(), {px, at(i - 1), px + step, at(i)});
  jfloatArray a = env_->NewFloatArray(jsize(lines.size()));
  if (!a) { env_->ExceptionClear(); return; }
  env_->SetFloatArrayRegion(a, 0, jsize(lines.size()), lines.data());
  env_->CallVoidMethod(paint_, set_color_, jint(kGrad0));
  env_->CallVoidMethod(paint_, set_stroke_width_, 2.5f);
  env_->CallVoidMethod(canvas_, draw_lines_, a, paint_);
  env_->DeleteLocalRef(a);
}

// Over the game: three numbers with their last minute, the latency's parts, then the headset's and the PC's state.
void Panel::PaintPerformance(const perf::History& h) {
  const Strings& t = french_ ? kFr : kEn;
  constexpr float kW = kPerfWide, kPad = 24, kIn = kW - 2 * kPad;
  Rect(0, 0, kW, kPerfHigh, 24, 0xD907061A);
  if (h.samples().empty()) { Text("…", kW / 2, kPerfHigh / 2.0f, 28, kDim, true, 1); return; }
  const perf::Sample& s = h.samples().back();
  char v[64], v2[64];

  std::vector<float> fps, lat, mbps;
  for (const perf::Sample& p : h.samples()) {
    fps.push_back(p.fps);
    lat.push_back(p.latency.total);
    mbps.push_back(p.mbps);
  }
  const auto peak = [](const std::vector<float>& x) { return *std::max_element(x.begin(), x.end()); };
  const float tw = (kIn - 40) / 3;
  const auto tile = [&](int i, const char* label, const char* value, const char* unit, const std::vector<float>& past, float top) {
    const float x = kPad + i * (tw + 20);
    Text(label, x, 40, 19, kDim);
    const float w = Text(value, x, 78, 34, kText, true);
    Text(unit, x + w + 8, 78, 19, kDim, false, 0, tw - w - 8);
    Sparkline(x, 92, tw, 44, past, top);
    Rect(x, 138, tw, 1, 0, kEdge);
  };
  std::snprintf(v, sizeof v, "%.0f", s.fps);
  std::snprintf(v2, sizeof v2, "/ %.0f Hz", s.hz);
  tile(0, t.images, v, v2, fps, std::max(s.hz, peak(fps)));
  std::snprintf(v, sizeof v, "%.0f", s.latency.total);
  tile(1, t.latency, v, "ms", lat, std::max(60.0f, peak(lat)));
  std::snprintf(v, sizeof v, "%.0f", s.mbps);
  tile(2, t.bitrate, v, "Mb/s", mbps, peak(mbps) * 1.15f);

  // The latency's parts: a bar, and each one's name and time under it. Without the PC's numbers, the first three are one.
  const uint32_t colors[5] = {0xFF338CED, 0xFFE76624, 0xFF00A888, 0xFFD28E05, 0xFFE24D8B};
  const float parts[5] = {s.latency.game, s.latency.encode, s.latency.network, s.latency.decode, s.latency.display};
  float sum = 0, x = kPad;
  for (float p : parts) sum += p;
  for (int i = 0; i < 5 && sum > 0; i++) {
    const float w = kIn * parts[i] / sum;
    if (w > 2) Rect(x, 160, w - 2, 22, 4, colors[i]);
    x += w;
  }
  for (int i = 0; i < 5; i++) {
    const float lx = kPad + (i % 3) * 212, ly = 214 + (i / 3) * 32.0f;
    Rect(lx, ly - 13, 13, 13, 3, colors[i]);
    if (s.pc || i > 2) std::snprintf(v, sizeof v, i ? "%.1f" : "%.0f", parts[i]);
    else std::snprintf(v, sizeof v, "–");
    const float w = Text(v, lx + 21, ly, 19, kText, true);
    Text(t.lat_parts[i], lx + 29 + w, ly, 19, kDim, false, 0, 175 - w);
  }

  // The headset on the left, the stream and the PC on the right.
  Rect(kPad, 268, kIn, 1, 0, kEdge);
  const auto line = [&](int col, int row, const char* label, const std::string& value) {
    const float lx = kPad + col * (kIn / 2 + 10), ly = 304 + row * 36.0f, w = kIn / 2 - 10;
    const float lw = Text(label, lx, ly, 19, kDim);
    Text(value, lx + w, ly, 19, kText, true, 2, w - lw - 12);
  };
  std::snprintf(v, sizeof v, "%d /s", s.lost);
  line(0, 0, t.lost, v);
  std::snprintf(v, sizeof v, "%.0f Hz", s.loop_hz);
  line(0, 1, t.app, v);
  std::string wifi = "–";
  if (s.wifi_mhz > 0) {
    std::snprintf(v, sizeof v, "%d Mb/s, %d dBm", s.wifi_mbps, s.wifi_dbm);
    wifi = v;
  }
  line(0, 2, "Wi-Fi", wifi);
  std::string device = "–";
  if (s.battery >= 0) {
    device = std::to_string(s.battery) + " %";
    if (s.temp_dc > 0) device += ", " + std::to_string((s.temp_dc + 5) / 10) + " °C";
  }
  line(0, 3, t.headset, device);
  line(1, 0, t.encoder, s.encoder.empty() ? "–" : s.encoder);
  std::snprintf(v, sizeof v, "%d px, %s", s.width, s.hevc ? "HEVC" : "H.264");
  line(1, 1, t.picture, v);
  std::snprintf(v, sizeof v, "%.0f /s", s.game_fps);
  line(1, 2, t.game, s.pc ? v : "–");
  std::snprintf(v, sizeof v, "%.0f Mb/s", s.target_mbps);
  line(1, 3, t.target, s.pc ? v : "–");
}

void Panel::PaintGameMenu() {
  const Strings& t = french_ ? kFr : kEn;
  const PanelModel& m = model_;
  const auto& c = m.ctl;
  Header("NewLink");
  LinkButton(int(L) + 250, 44, 340, 48);
  ConnectionChip(PcAndLink(), R);

  // The stream in three tiles.
  char v[64], sub[64];
  const float tw = (W - 32) / 3, ty = 122, th = 96;
  struct { const char* label; std::string value, sub; } tiles[3];
  std::snprintf(v, sizeof v, t.per_eye, m.eye_width);
  std::snprintf(sub, sizeof sub, "%.0f Hz", m.fps);
  tiles[0] = {t.picture, v, sub};
  std::snprintf(v, sizeof v, "%.0f Mb/s", m.mbps);
  tiles[1] = {t.bitrate, v, ""};
  std::snprintf(v, sizeof v, "%.1f ms", m.decode_ms);
  tiles[2] = {t.decoding, v, t.per_frame};
  for (int i = 0; i < 3; i++) {
    const float x = L + i * (tw + 16);
    Glass(x, ty, tw, th, 20, kSurface);
    Text(tiles[i].label, x + 22, ty + 34, kSmall, kDim);
    const float vw = Text(tiles[i].value, x + 22, ty + 74, 28, kText, true, 0, tw - 44);
    if (!tiles[i].sub.empty()) Text(tiles[i].sub, x + 34 + vw, ty + 74, kSmall, kDim, false, 0, tw - 56 - vw);
  }

  {
    PanelAction a{PanelAction::kSetting, {}};
    a.setting = &MenuSettings::performance;
    a.value = !m.settings.performance;
    ButtonAt(int(R) - 420, 226, 420, 44, a.value ? t.performance_off : t.performance_on, a, !a.value);
  }

  // Settings, one row each: name (and a note) on the left, the choices on the right.
  // Four rows of 84 pixels, or five of 70 when local dimming is offered.
  const bool five = m.dimming_available;
  const int step = five ? 70 : 84, rh = step - 8, ch = five ? 46 : 56, pad = (rh - ch) / 2;
  Text(t.picture_sound, L, five ? 260 : 268, 22, kText, true);
  const int cx = int(L + 300), cw = int(R - L - 300);
  float y = five ? 278 : 290;
  auto row = [&](const char* name, const char* note) {
    Glass(L, y, W, rh, 20, 0x0AFFFFFF);
    Text(name, L + 24, y + (note ? rh / 2 - 4 : rh / 2 + 8), 21, kText, true);
    if (note) Text(note, L + 24, y + rh / 2 + 20, 15, kDim, false, 0, 270);
  };
  // Post-Sharpening (on the headset, after decoding): Auto (the PC's), then fixed levels.
  {
    row(t.sharpness, m.sharpen_by_runtime ? t.sharpness_runtime : nullptr);
    const int levels[] = {-1, 0, 25, 50, 75, 100};
    std::vector<std::string> labels = {t.auto_, t.off, t.low, t.medium, t.high, t.max};
    std::vector<PanelAction> acts;
    int sel = 0;
    for (int i = 0; i < 6; i++) {
      PanelAction a{PanelAction::kSharpen, {}};
      a.value = levels[i];
      acts.push_back(a);
      if (levels[i] == (m.sharpen_by_runtime ? 0 : m.sharpen)) sel = i;
    }
    Choices(cx, int(y + pad), cw, ch, labels, sel, acts, !m.sharpen_by_runtime);
    y += step;
  }
  // Colours: Auto (the PC's), natural, vivid, saturated.
  {
    row(t.colors, nullptr);
    std::vector<std::string> labels = {t.auto_, t.natural, t.vivid, t.saturated};
    std::vector<PanelAction> acts;
    for (int i = -1; i <= 2; i++) {
      PanelAction a{PanelAction::kColor, {}};
      a.value = i;
      acts.push_back(a);
    }
    Choices(cx, int(y + pad), cw, ch, labels, std::max(-1, std::min(2, m.color)) + 1, acts);
    y += step;
  }
  // Local dimming: on or off (only on headsets that offer it).
  if (m.dimming_available) {
    row(t.dimming, t.dimming_note);
    PanelAction on{PanelAction::kDimming, {}}, off{PanelAction::kDimming, {}};
    on.value = 1;
    Choices(cx, int(y + pad), cw, ch, {t.on, t.off}, m.dimming ? 0 : 1, {on, off});
    y += step;
  }
  // PC sound: minus, a bar with the level, plus.
  {
    row(t.pc_sound, nullptr);
    PanelAction down{PanelAction::kVolume, {}}, up{PanelAction::kVolume, {}};
    down.value = std::max(0, m.volume - 10);
    up.value = std::min(100, m.volume + 10);
    ButtonAt(cx, int(y + pad), 80, ch, "−", down, false, m.volume > 0);
    ButtonAt(cx + cw - 80, int(y + pad), 80, ch, "+", up, false, m.volume < 100);
    const float bx = cx + 100, bw = cw - 200, by = y + pad + ch / 2.0f - 6;
    Rect(bx, by, bw, 12, 6, 0x1FFFFFFF);
    if (m.volume > 0) Gradient(bx, by, std::max(12.0f, bw * m.volume / 100.0f), 12, 6, kGrad0, kGrad1, true);
    char pct[32];
    if (m.volume > 0) std::snprintf(pct, sizeof pct, "%d %%", m.volume);
    else std::snprintf(pct, sizeof pct, "%s", t.muted);
    Text(pct, bx + bw / 2, by - 8, 17, kDim, false, 1);
    y += step;
  }
  // Microphone: on or muted (only when the PC uses it).
  {
    row(t.microphone, m.mic_used ? nullptr : t.mic_unused);
    PanelAction on{PanelAction::kMic, {}}, off{PanelAction::kMic, {}};
    on.value = 1;
    Choices(cx, int(y + pad), cw, ch, {t.on, t.muted}, m.mic ? 0 : 1, {on, off}, m.mic_used);
    y += step;
  }
  Text(t.saved_hint, L, y + 18, 16, kFaint, false, 0, W);

  if (m.vr_activity) ButtonAt(int(L), 668, 320, 64, t.back_home, {PanelAction::kBackHome, {}}, false);
  if (c.flags & nlc::kGameRunning) {
    ButtonAt(int(L) + 340, 668, 300, 64, t.quit_game, {PanelAction::kQuitGame, {}}, false);
    // Only NewLink's OpenXR runtime listens to it (SteamVR has its own recentring).
    ButtonAt(int(L) + 660, 668, 224, 64, t.recenter, {PanelAction::kRecenter, {}}, false);
  }
  ButtonAt(int(R) - 280, 668, 280, 64, t.resume, {PanelAction::kResume, {}}, true);
  Footer();
}

// The immersive activity opened for the Library: the PC's OpenXR games, two columns.
void Panel::PaintLibrary() {
  const Strings& t = french_ ? kFr : kEn;
  const auto& c = model_.ctl;
  if (model_.library_settings && c.has_lib_settings) { PaintLibrarySettings(); return; }
  Header(t.library_title);
  ConnectionChip(PcAndLink(), R);
  const bool asked = c.launch_target == nlc::kGame;
  const bool starting = asked && NowNs() - c.launch_ns < 60000000000 &&
                        (c.launch_result < 0 || c.launch_result == nlc::kStarted || c.launch_result == nlc::kAlreadyRunning);
  if (c.library.empty()) {
    Wrap(t.library_empty, L, 300, 28, 40, W, kText);
  } else {
    Text(starting ? t.game_starting : Format(t.library_waiting, c.connected ? c.connected_name : "PC"), L, 160, 22,
         starting ? kText : kDim, false, 0, W);
    // Covers in two rows of six, Steam's portrait format (2:3); pages of 12 past that.
    const int cw = 128, ch = 192, gap = int((W - 6 * cw) / 5), per = 12;
    const int pages = int((c.library.size() + per - 1) / per), page = std::clamp(model_.library_page, 0, pages - 1);
    for (int k = 0; k < per && page * per + k < int(c.library.size()); k++) {
      const auto& g = c.library[size_t(page * per + k)];
      PanelAction a{PanelAction::kLaunchGame, {}};
      a.value = int(g.id);
      CoverAt(int(L) + (k % 6) * (cw + gap), 190 + (k / 6) * (ch + 48), cw, ch, g, a, !starting);
    }
    if (pages > 1) {   // ‹ 1 / 3 › between the bottom buttons
      PanelAction prev{PanelAction::kLibraryPage, {}}, next{PanelAction::kLibraryPage, {}};
      prev.value = page - 1;
      next.value = page + 1;
      const int mid = kWidth / 2;
      ButtonAt(mid - 150, 668, 72, 64, "‹", prev, false, page > 0);
      ButtonAt(mid + 78, 668, 72, 64, "›", next, false, page < pages - 1);
      char n[32];
      std::snprintf(n, sizeof n, "%d / %d", page + 1, pages);
      Text(n, float(mid), 708, 22, kDim, true, 1);
    }
  }
  if (asked && c.launch_result == nlc::kFailed) Text(t.game_failed, L, 650, kSmall + 1, kWarn, false, 0, W);
  ButtonAt(int(L), 668, 320, 64, t.back_home, {PanelAction::kBackHome, {}}, false);
  if (c.has_lib_settings) ButtonAt(int(R) - 300, 668, 300, 64, t.settings, {PanelAction::kLibrarySettings, {}}, false, !starting);
  Footer();
}

void Panel::Slider(int x, int y, int w, int h, int value, int lo, int hi, int step, PanelAction a,
                   const std::string& label, bool enabled) {
  PanelAction down = a, up = a;
  down.value = std::max(lo, value - step);
  up.value = std::min(hi, value + step);
  ButtonAt(x, y, 80, h, "−", down, false, enabled && value > lo);
  ButtonAt(x + w - 80, y, 80, h, "+", up, false, enabled && value < hi);
  const float bx = x + 110, bw = w - 220, by = y + h / 2.0f + 4;
  const float f = std::clamp(float(value - lo) / float(hi - lo), 0.0f, 1.0f);
  Rect(bx, by, bw, 12, 6, 0x1FFFFFFF);
  Gradient(bx, by, std::max(12.0f, bw * f), 12, 6, kGrad0, kGrad1, true);
  Circle(bx + bw * f, by + 6, 13, kText);
  Text(label, bx + bw / 2, by - 14, 19, kText, true, 1);
  const int n = (hi - lo) / step;
  for (int i = 0; i <= n; i++) {   // invisible targets, one per value, over the bar
    a.value = lo + i * step;
    const float sx = bx + bw * (i - 0.5f) / n;
    buttons_.push_back({int(sx), y, int(bw / n) + 1, h, a, enabled});
  }
}

// The Library's settings: how its games render and stream, chosen before starting one.
void Panel::PaintLibrarySettings() {
  const Strings& t = french_ ? kFr : kEn;
  const auto& c = model_.ctl;
  const auto& s = c.lib_settings;
  Header(t.library_settings);
  ConnectionChip(PcAndLink(), R);
  const int rh = 104, cx = int(L + 380), cw = int(R - L - 380), ch = 60;
  float y = 160;
  auto row = [&](const char* name, const char* note) {
    Glass(L, y, W, rh, 20, 0x0AFFFFFF);
    Text(name, L + 24, y + (note ? rh / 2 - 6 : rh / 2 + 8), 22, kText, true);
    if (note) Wrap(note, L + 24, y + rh / 2 + 20, 15, 19, 340, kDim);
  };
  char v[64];
  row(t.render_res, t.render_note);
  std::snprintf(v, sizeof v, t.per_eye, int(s.eye_size));
  Slider(cx, int(y + (rh - ch) / 2), cw, ch, int(s.eye_size), 1440, 3168, 96, {PanelAction::kRenderSize, {}}, v);
  y += rh + 14;
  row(t.bitrate, t.bitrate_note);
  std::snprintf(v, sizeof v, "%d Mb/s", int(s.mbps));
  Slider(cx, int(y + (rh - ch) / 2), cw, ch, int(s.mbps), 20, 200, 10, {PanelAction::kLibBitrate, {}}, v);
  y += rh + 14;
  row(t.pc_sound, nullptr);
  PanelAction on{PanelAction::kLibAudio, {}}, off{PanelAction::kLibAudio, {}};
  on.value = 1;
  Choices(cx, int(y + (rh - ch) / 2), cw, ch, {t.on, t.muted}, s.audio ? 0 : 1, {on, off});
  y += rh + 14;
  Text(t.library_saved, L, y + 20, 17, kFaint, false, 0, W);
  ButtonAt(int(L), 668, 380, 64, t.back_library, {PanelAction::kLibraryBack, {}}, true);
  Footer();
}

// Connected to a PC: what to start, three cards side by side (SteamVR, the Library, the desktop), each with its
// button at the same place.
void Panel::PaintHome() {
  const Strings& t = french_ ? kFr : kEn;
  const auto& c = model_.ctl;
  Header("NewLink");
  ButtonAt(int(R) - 220, 46, 220, 48, t.change_pc, {PanelAction::kShowList, {}}, false);
  ConnectionChip(PcAndLink(), R - 236);
  Text(t.home_title, L, 172, 28, kText, true);
  const float gap = 24, cw = (W - 2 * gap) / 3, cy = 200, ch = 430;
  const int by = int(cy + ch - 96), bw = int(cw - 64);
  // A card: glass (the first one tinted with the accent), an icon tile, the title and what it does.
  auto card = [&](float x, bool main, const char* title, const char* desc) {
    if (main) {
      Gradient(x, cy, cw, ch, 28, 0x337088FF, 0x149D7BF0);
      Gradient(x, cy, cw, ch, 28, kEdge, kEdgeSoft, false, 1.5f);
      Gradient(x + 32, cy + 32, 64, 64, 18, kGrad0, kGrad1);
    } else {
      Glass(x, cy, cw, ch, 28, kSurface);
      Glass(x + 32, cy + 32, 64, 64, 18, kSurfaceHover);
    }
    Text(title, x + 116, cy + 76, 28, kText, true, 0, cw - 140);
    Wrap(desc, x + 32, cy + 140, 20, 30, cw - 64, kDim);
  };

  // SteamVR, the main choice.
  card(L, true, t.steamvr, t.steamvr_desc);
  Text("VR", L + 64, cy + 72, 24, kOnAccent, true, 1);
  bool running = c.flags & nlc::kSteamVrRunning;
  bool waiting = c.launch_target == nlc::kSteamVr && c.launch_result < 0 && NowNs() - c.launch_ns < 30000000000;
  bool failed = c.launch_target == nlc::kSteamVr && c.launch_result == nlc::kFailed;
  bool started = c.launch_target == nlc::kSteamVr &&
                 (c.launch_result == nlc::kStarted || c.launch_result == nlc::kAlreadyRunning);
  if (failed) Text(t.steamvr_failed, L + 32, by - 22, kSmall + 1, kWarn, false, 0, cw - 64);
  if (running && !model_.stream_on)
    ButtonAt(int(L + 32), by, bw, 64, t.join_steamvr, {PanelAction::kLaunchSteamVr, {}}, true);
  else if (running) ButtonAt(int(L + 32), by, bw, 64, t.steamvr_waiting, {}, true, false);
  else if (waiting || (started && NowNs() - c.launch_ns < 60000000000))
    ButtonAt(int(L + 32), by, bw, 64, t.starting, {}, true, false);
  else ButtonAt(int(L + 32), by, bw, 64, t.start_steamvr, {PanelAction::kLaunchSteamVr, {}}, true);

  // The Library: OpenXR games on NewLink's own runtime, without SteamVR (docs/openxr-library.md).
  const float lx = L + cw + gap;
  card(lx, false, t.library_title, t.library_desc);
  for (int i = 0; i < 3; i++) Rect(lx + 45 + i * 14, cy + 50, 10, 28, 3, kText);   // three game covers
  {
    const float pw = Measure(t.beta, 14, true) + 22;   // a "Beta" pill under the title
    Rect(lx + 116, cy + 88, pw, 26, 13, 0x339D7BF0);
    Text(t.beta, lx + 116 + pw / 2, cy + 106, 14, kAccent2, true, 1);
  }
  ButtonAt(int(lx + 32), by, bw, 64, t.library, {PanelAction::kLaunchLibrary, {}}, false, !model_.stream_on);

  // The PC's desktop.
  const float dx = L + 2 * (cw + gap);
  card(dx, false, t.desktop, t.desktop_desc);
  Rect(dx + 46, cy + 48, 36, 24, 4, kText, 3);     // a screen
  Rect(dx + 58, cy + 74, 12, 6, 2, kText);         // its stand
  const bool d_waiting = c.launch_target == nlc::kDesktop && c.launch_result < 0 && NowNs() - c.launch_ns < 30000000000;
  const bool d_started = c.launch_target == nlc::kDesktop &&
                         (c.launch_result == nlc::kStarted || c.launch_result == nlc::kAlreadyRunning) &&
                         NowNs() - c.launch_ns < 20000000000;
  const bool d_failed = c.launch_target == nlc::kDesktop && c.launch_result == nlc::kFailed;
  const bool d_old = c.launch_target == nlc::kDesktop && c.launch_result == nlc::kUnsupported;
  if (d_old) Text(t.desktop_update, dx + 32, by - 22, kSmall + 1, kWarn, false, 0, cw - 64);
  else if (d_failed) Text(t.desktop_failed, dx + 32, by - 22, kSmall + 1, kWarn, false, 0, cw - 64);
  if (d_waiting || d_started) ButtonAt(int(dx + 32), by, bw, 64, t.opening_desktop, {}, true, false);
  else ButtonAt(int(dx + 32), by, bw, 64, t.show_desktop, {PanelAction::kLaunchDesktop, {}}, false);

  Text(t.menu_hint_home, L, 676, kSmall, kFaint, false, 0, W);
  if (c.update > kNoUpdate && c.update <= kUpdateOtherKey) {   // a newer version of this app, on the PC
    const bool coming = c.update == kUpdateDownloading || c.update == kUpdateReady;
    ButtonAt(int(L), 696, 200, 52, coming ? std::to_string(c.update_percent) + " %" : t.update, {PanelAction::kUpdate, {}}, true, !coming);
    const bool warn = c.update >= kUpdateNotAllowed;
    const bool line = c.update <= kUpdateReady;   // one line, level with the button
    Wrap(Format(t.update_notes[c.update], c.update_version), L + 216, line ? 728 : 708, line ? kSmall : 16, 20, W - 216 - 396, warn ? kWarn : kDim);
  }
  LinkButton(int(R) - 380, 696, 380, 52);
  Footer();
}

// Three loading dots: a wave of light and a small rise runs through them every 1.2 s.
void Panel::Dots(float y) {
  dots_ = true;
  const float phase = float(NowNs() % 1200000000) / 1200000000.0f;
  for (int i = 0; i < 3; i++) {
    const float k = 0.5f - 0.5f * std::cos(6.2831853f * (phase - i * 0.16f));   // 0..1, each dot a little later
    const float lit = k * k;
    Circle(kWidth / 2.0f - 30 + i * 30, y - 6 * lit, 7 + 2 * lit, (uint32_t(0x55 + 0xAA * lit) << 24) | 0x9D7BF0);
  }
}

// Not connected: the PCs heard on the network.
void Panel::PaintPcList() {
  const Strings& t = french_ ? kFr : kEn;
  const auto& c = model_.ctl;
  Header(t.choose_pc);
  if (c.pcs.empty()) {
    Dots(300);
    Text(t.searching, kWidth / 2.0f, 380, 32, kText, true, 1);
    Wrap(t.searching_hint, L + 160, 430, 22, 32, W - 320, kDim);
  } else {
    Wrap(t.list_hint, L, 148, kBody, 30, W, kDim);
    float y = 196;
    for (size_t i = 0; i < c.pcs.size() && i < 4; i++, y += 120) {
      const auto& p = c.pcs[i];
      if (p.last_used) {
        Gradient(L, y, W, 104, 24, 0x337088FF, 0x149D7BF0, true);
        Gradient(L, y, W, 104, 24, kEdge, kEdgeSoft, false, 1.5f);
      } else {
        Glass(L, y, W, 104, 24, kSurface);
      }
      // A screen as the PC's icon.
      Rect(L + 28, y + 30, 52, 36, 6, p.last_used ? kAccent : kDim, 3);
      Rect(L + 46, y + 70, 16, 6, 2, p.last_used ? kAccent : kDim);
      Text(p.name, L + 104, y + 48, 26, kText, true, 0, W - 400);
      std::string sub = p.away ? t.link_names[p.lan ? nlc::kLinkWifi : nlc::kLinkInternet] : p.last_used ? t.last_used : t.available;
      if (p.flags & nlc::kSteamVrRunning) sub += std::string(" · ") + t.steamvr_open;
      Text(sub, L + 104, y + 80, kSmall, kDim, false, 0, W - 400);
      PanelAction a{PanelAction::kChoose, p.id};
      ButtonAt(int(R) - 248, int(y) + 22, 220, 60, t.connect, a, p.last_used);
    }
  }
  ButtonAt(int(L), 696, 380, 52, t.address, {PanelAction::kAddressPage, {}}, false);
  LinkButton(int(R) - 380, 696, 380, 52);
  Footer();
}

// The Internet address of a PC, typed on a keypad.
void Panel::PaintAddress() {
  const Strings& t = french_ ? kFr : kEn;
  const auto& c = model_.ctl;
  const float cw = 560, kx = L + cw + 48;
  Header(t.address_title);
  Glass(L, 176, cw, 88, 24, kSurface);
  Text(address_.empty() ? "0.0.0.0" : address_, L + 28, 234, 38, address_.empty() ? kFaint : kText, true, 0, cw - 56);
  const bool failed = c.call == Control::Snapshot::kUnreachable || c.call == Control::Snapshot::kRefused;
  Wrap(failed ? c.call == Control::Snapshot::kRefused ? t.call_refused : c.lan ? t.call_unreachable_lan : t.call_unreachable : t.address_hint, L, 310, 22, 32, cw,
       failed ? kWarn : kDim);
  in_addr parsed;
  PanelAction call{PanelAction::kCallAddress, {}};
  call.text = address_;
  ButtonAt(int(L), 520, int(cw), 72, t.connect, call, true, inet_pton(AF_INET, address_.c_str(), &parsed) == 1);
  const char* keys = "123456789.0<";
  const int kw = int(R - kx - 32) / 3;
  for (int i = 0; i < 12; i++) {
    PanelAction a{PanelAction::kAddressKey, {}};
    a.value = keys[i];
    ButtonAt(int(kx) + i % 3 * (kw + 16), 176 + i / 3 * 124, kw, 108, keys[i] == '<' ? "⌫" : std::string(1, keys[i]), a, false);
  }
  ButtonAt(int(L), 696, 220, 52, t.back, {PanelAction::kAddressPage, {}}, false);
  Footer();
}

void Panel::Paint() {
  const Strings& t = french_ ? kFr : kEn;
  const PanelModel& m = model_;
  const auto& c = m.ctl;
  buttons_.clear();
  dots_ = false;
  Clear();

  // The window in desktop mode: only a bar under the PC's screen (the rest stays transparent), with a button per PC
  // screen (the one shown highlighted), the keyboard's and one to leave. The keyboard goes above the bar in the window,
  // under it in the VR view, where the bar stays right under the screen.
  if (m.window && m.desktop) {
    const int y = kHeight - (m.vr_activity ? DesktopStrip() : kDesktopBar);
    Gradient(0, float(y), kWidth, kDesktopBar, 24, 0xF207061A, 0xF2020205);
    Gradient(0, float(y), kWidth, kDesktopBar, 24, kEdge, kEdgeSoft, false, 1.5f);
    const int n = std::min(8, std::max(1, m.desktop_screens));
    // In the VR view ("Big screen"): the screen's width instead, and a way back to the window.
    const bool vr = m.vr_activity;
    const int quit_w = vr ? 220 : 250, big_w = vr ? 290 : 230, size_w = vr ? 64 + 84 + 64 + 24 : 0, gap = 12, key_w = 64;
    const int room = kWidth - 24 - quit_w - gap - big_w - size_w - gap - key_w - 36;
    const int bw = std::min(170, (room - (n - 1) * gap) / n);
    for (int i = 0; i < n; i++) {
      char s[32];
      std::snprintf(s, sizeof s, t.screen_n, i + 1);
      PanelAction a{PanelAction::kSelectScreen, {}};
      a.screen = i;
      ButtonAt(24 + i * (bw + gap), y + 10, bw, 52, s, a, i == m.desktop_screen);
    }
    // The system sets the window's size in space: a bigger screen is the VR view's, sized there (1.4 to 4 m).
    const int bx = kWidth - 24 - quit_w - gap - big_w;
    ButtonAt(bx, y + 10, big_w, 52, vr ? t.leave_big_screen : t.big_screen, {PanelAction::kBigScreen, {}}, false);
    const int kx = bx - size_w - gap - key_w;
    ButtonAt(kx, y + 10, key_w, 52, "", {PanelAction::kKeyboard, {}}, keyboard_open_);
    Rect(kx + 13.0f, y + 24.0f, 38, 24, 5, kText, 2);   // a keyboard as its icon
    for (int i = 0; i < 4; i++) Rect(kx + 19.0f + 7 * i, y + 30.0f, 4, 4, 1, kText);
    Rect(kx + 23.0f, y + 39.0f, 18, 3, 1, kText);
    if (vr) {
      const int sx = bx - size_w;
      PanelAction down{PanelAction::kScreenSize, {}}, up{PanelAction::kScreenSize, {}};
      down.value = std::max(140, m.desktop_size - 20);
      up.value = std::min(400, m.desktop_size + 20);
      ButtonAt(sx, y + 10, 64, 52, "−", down, false, m.desktop_size > 140);
      char size[16];
      std::snprintf(size, sizeof size, "%.1f m", m.desktop_size / 100.0f);
      Text(size, sx + 64 + 42, y + 10 + 26 + 20 * 0.36f, 20, kText, true, 1);
      ButtonAt(sx + 64 + 84, y + 10, 64, 52, "+", up, false, m.desktop_size < 400);
    }
    ButtonAt(kWidth - 24 - quit_w, y + 10, quit_w, 52, t.quit_desktop, {PanelAction::kQuitDesktop, {}}, false);
    if (keyboard_open_) PaintKeyboard(vr ? y + kDesktopBar : y - kKeyboard);
    return;
  }

  Background();
  if (link_open_ && !c.pairing) { PaintLink(); return; }
  if (passthrough_open_ && !c.pairing) { PaintPassthrough(); return; }

  // The immersive activity before SteamVR's picture arrives.
  if (m.vr_activity && !m.streaming && !(m.vr_home && c.launch_target == 0)) {
    // The Library (NewLink's OpenXR runtime): its games, or a runtime server started by hand (no SteamVR asked).
    const bool library = c.launch_target == nlc::kLibrary || c.launch_target == nlc::kGame ||
                         (c.launch_target == 0 && c.connected && !(c.flags & nlc::kSteamVrRunning));
    if (library) { PaintLibrary(); return; }
    const bool desk = c.launch_target == nlc::kDesktop;   // the window's "Big screen"
    Header(desk ? t.desktop : t.steamvr);
    Dots(290);
    Text(desk ? std::string(t.opening_desktop)
              : Format(t.steamvr_connecting, c.connected ? c.connected_name : c.last_name.empty() ? "PC" : c.last_name),
         kWidth / 2.0f, 370, 28, kText, true, 1, W);
    ButtonAt(kWidth / 2 - 200, 480, 400, 64, t.back_home, {PanelAction::kBackHome, {}}, false);
    LinkButton(kWidth / 2 - 200, 564, 400, 64);
    Footer();
    return;
  }
  if (m.streaming && m.menu_open) { PaintGameMenu(); return; }

  // A PC that is not paired yet: the code to type on it.
  if (c.pairing) {
    Header(Format(t.pair_title, c.pairing_pc));
    std::string spaced = c.pairing_code.substr(0, 3) + " " + c.pairing_code.substr(3);
    Gradient(kWidth / 2.0f - 270, 180, 540, 180, 32, 0x407088FF, 0x1F9D7BF0);
    Gradient(kWidth / 2.0f - 270, 180, 540, 180, 32, kEdge, kEdgeSoft, false, 1.5f);
    Text(spaced, kWidth / 2.0f, 304, 96, kText, true, 1);
    Wrap(c.call ? t.pair_hint_away : Format(t.pair_hint, c.pairing_pc), L + 120, 430, 23, 34, W - 240, kDim);
    if (c.pairing_wrong) Text(t.pair_wrong, kWidth / 2.0f, 548, 22, kWarn, false, 1, W);
    ButtonAt(kWidth / 2 - 200, 600, 400, 64, t.other_pc, {PanelAction::kShowList, {}}, false);
    Footer();
    return;
  }

  if (c.connected) { PaintHome(); return; }

  if (c.wanting) {
    bool heard = false;
    for (auto& p : c.pcs) heard |= p.id == c.wanted.id;
    std::string name = c.wanted.name.empty() ? "PC" : c.wanted.name;
    Header("NewLink");
    Dots(270);
    Text(Format(c.remote && !c.lan ? t.remote_connecting : heard ? t.connecting_to : t.waiting_for, name), kWidth / 2.0f, 350, 36, kText, true, 1, W);
    if (!heard) Text(c.remote && !c.lan ? t.remote_hint : t.waiting_hint, kWidth / 2.0f, 404, 22, kDim, false, 1, W);
    ButtonAt(kWidth / 2 - 200, 500, 400, 64, t.other_pc, {PanelAction::kShowList, {}}, false);
    LinkButton(kWidth / 2 - 200, 584, 400, 64);
    Footer();
    return;
  }

  if (c.call == Control::Snapshot::kCalling) {
    Header("NewLink");
    Dots(270);
    Text(Format(c.lan ? t.connecting_to : t.remote_connecting, c.call_host), kWidth / 2.0f, 350, 36, kText, true, 1, W);
    ButtonAt(kWidth / 2 - 200, 500, 400, 64, t.other_pc, {PanelAction::kShowList, {}}, false);
    Footer();
    return;
  }

  if (address_open_) { PaintAddress(); return; }
  PaintPcList();
}

PanelAction Panel::Update(const PanelModel& m, float u, float v, bool click) {
  model_ = m;
  // What the screen shows, rounded so that the stats repaint about once per second at most.
  char sig[512];
  const auto& c = m.ctl;
  bool waiting_launch = c.launch_target && c.launch_result < 0 && NowNs() - c.launch_ns < 30000000000;
  bool recent_start = c.launch_target && c.launch_result >= 0 && NowNs() - c.launch_ns < 60000000000;
  std::snprintf(sig, sizeof sig, "%d%d%d%d|%s|%s|%u|%d|%d%d|%d|%.0f|%.0f|%.1f|%d%d/%d|%d|%d%d|%d,%d,%d,%d,%d,%d,%d,%d,%d%d",
                m.streaming, m.menu_open, c.connected, c.wanting, c.connected_name.c_str(), c.wanted.name.c_str(),
                c.flags, c.launch_result, waiting_launch, recent_start, m.eye_width, m.fps, m.mbps, m.decode_ms,
                m.desktop, m.desktop_screen, m.desktop_screens, c.launch_target * 2 + m.stream_on, m.window,
                m.vr_activity, m.sharpen, m.pc_sharpen, m.sharpen_by_runtime, m.color, m.pc_color, m.volume, m.mic,
                m.mic_used, m.dimming_available, m.dimming);
  std::string s = sig;
  if (c.pairing) s += "|pair " + c.pairing_pc + c.pairing_code + (c.pairing_wrong ? "!" : "");
  for (auto& p : c.pcs) s += "|" + p.name + (p.last_used ? "*" : "") + std::to_string(p.flags) + std::to_string(p.id[0]) + (p.away ? "a" : "");
  for (auto& g : c.library) s += "|g" + std::to_string(g.id) + g.name + (g.cover ? "*" : "");
  s += "|z" + std::to_string(m.desktop_size) + "|lp" + std::to_string(m.library_page) + "|ls" + std::to_string(m.library_settings) + std::to_string(c.has_lib_settings) + "," +
       std::to_string(c.lib_settings.eye_size) + "," + std::to_string(c.lib_settings.mbps) + "," +
       std::to_string(c.lib_settings.audio);
  s += "|u" + std::to_string(c.update) + "," + std::to_string(c.update_percent) + c.update_version;
  if (dots_) s += "|d" + std::to_string(NowNs() / 33000000);   // the loading dots move: 30 repaints per second
  if (m.streaming && !m.menu_open) link_open_ = false;   // the menu closed
  s += std::string("|r") + (c.remote ? "1" : "0") + (m.usb_sharing ? "1" : "0") + std::to_string(c.link) + std::to_string(c.link_mode) + (link_open_ ? "o" : "");
  s += std::string("|p") + (passthrough_open_ ? "o" : "") + ((m.features & nlc::kFeatPassthrough) ? "1" : "0") + std::to_string(m.settings.passthrough) +
       std::to_string(m.settings.key) + "," + std::to_string(m.settings.key_color) + "," + std::to_string(m.settings.key_tolerance);
  s += "|o" + std::to_string(m.settings.performance);
  if (c.connected || c.wanting) address_open_ = false;   // the address led to a PC
  s += "|a" + std::to_string(c.call) + (address_open_ ? "o" + address_ : "");
  signature_ = s;

  cursor_u_ = u;
  cursor_v_ = v;
  int hover = -1;
  float px = u * kWidth, py = v * kHeight;
  for (size_t i = 0; i < buttons_.size(); i++) {
    const Button& b = buttons_[i];
    if (b.enabled && px >= b.x && px < b.x + b.w && py >= b.y && py < b.y + b.h) hover = int(i);
  }
  hover_ = hover;
  PanelAction act;
  if (click && hover >= 0) act = buttons_[size_t(hover)].action;
  if (act.kind == PanelAction::kLinkPage) {   // painted from the next frame on
    link_open_ = !link_open_;
    act = {};
  } else if (act.kind == PanelAction::kPassthroughPage) {
    passthrough_open_ = !passthrough_open_;
    link_open_ = false;
    act = {};
  } else if (act.kind == PanelAction::kAddressPage) {
    address_open_ = !address_open_;
    if (!address_open_) act.kind = PanelAction::kShowList;   // also forgets how the last call ended
    else act = {};
  } else if (act.kind == PanelAction::kAddressKey) {
    if (act.value != '<') { if (address_.size() < 15) address_ += char(act.value); }
    else if (!address_.empty()) address_.pop_back();
    act = {};
  } else if (act.kind == PanelAction::kKeyboard) {
    if (keyboard_open_) HideKeyboard();
    else keyboard_open_ = true;
    painted_.clear();
  } else if (act.kind == PanelAction::kKey) {
    if (!keyboard_.Press(act.key.key, &act.key)) act = {};
    painted_.clear();   // its capitals and lit keys changed
  }
  if (signature_ != painted_ || hover_ != painted_hover_) {
    Paint();   // may change the buttons; hover is recomputed next frame
    Upload();
    painted_ = signature_;
    painted_hover_ = hover_;
  }
  return act;
}

bool Panel::UpdatePerformance(const perf::History& h) {
  const std::string s = "performance" + std::to_string(h.count());
  if (painted_ == s) return false;
  buttons_.clear();   // the menu's, painted over
  Clear();
  PaintPerformance(h);
  Upload(kPerfWide, kPerfHigh);
  painted_ = s;
  return true;
}

void Panel::DrawPerformance() {
  cursor_u_ = cursor_v_ = -1;
  glEnable(GL_SCISSOR_TEST);
  glScissor(0, kHeight - kPerfHigh, kPerfWide, kPerfHigh);   // GL: row 0 is the bottom
  Draw();
  glDisable(GL_SCISSOR_TEST);
}

void Panel::HideKeyboard() {
  if (!keyboard_open_) return;
  keyboard_open_ = false;
  keyboard_ = {};
  painted_.clear();
}

bool Panel::Hit(float u, float v) const { return u >= 0 && u <= 1 && v >= 0 && v <= 1; }

void Panel::Draw(bool blend) {
  if (blend) {
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   // Android bitmaps are premultiplied
  } else {
    glDisable(GL_BLEND);
  }
  glUseProgram(program_);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, tex_);
  glUniform1i(glGetUniformLocation(program_, "tex"), 0);
  bool on = cursor_shown_ && cursor_u_ >= 0 && cursor_u_ <= 1 && cursor_v_ >= 0 && cursor_v_ <= 1;
  glUniform2f(glGetUniformLocation(program_, "cursor"), on ? cursor_u_ * kWidth : -1.0f, on ? cursor_v_ * kHeight : -1.0f);
  glUniform1f(glGetUniformLocation(program_, "time"), float(NowNs() % 60000000000) * 1e-9f);
  glBindVertexArray(vao_);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glDisable(GL_BLEND);
}
