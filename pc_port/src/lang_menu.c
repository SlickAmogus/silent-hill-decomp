/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lang_text.h"
#include "lang_pack.h"
#include "lang_ru.h"
#include "lang_ar.h"
#include "lang_jpn.h"
#include "pc_kanji.h"

#include <string.h>

#include "game.h"
#include "bodyprog/text/text_draw.h"
#include "font_region.h"
#include "main/fileinfo.h"
#include "pc_config.h"

/* Port-written menu translations (DE/FR/ES/IT). Retail PAL shipped ENGLISH
 * menus in every language (probe-verified from its OPTION.BIN/SAVELOAD.BIN)
 * — the disc has no menu strings to reuse — so this table is our own
 * translation layer, applied through the Gfx_StringDraw chokepoint: any
 * drawn string that exactly matches a key renders translated, everything
 * else (PC Options, ranking, debug) stays English. Keys are the exact
 * compiled literals, including \x07 color prefixes and \x01 kerning bytes.
 *
 * Writing rules for entries:
 * - '_' is the space stand-in, '\n' breaks lines (US menu dialect).
 * - Accents are Latin-1 bytes resolved by the PAL font (font_region.c).
 *   Uppercase accents beyond A-acute/E-acute/A-O-U-diaeresis degrade to a
 *   combining mark + '*', so translations avoid them (French caps drop
 *   accents per its own typography).
 * - A hex escape followed by a hex-digit letter must be split ("\xFC" "ber"),
 *   or C consumes the letter into the escape.
 * - NULL = keep the English text for that language. */

typedef struct {
    const char* us;
    const char* tr[4]; /* de, fr, es, it */
} s_MenuTranslation;

static const s_MenuTranslation s_MenuTr[] = {
    /* --- Title menu + difficulty --- */
    { "LOAD",     { "LADEN",  "CHARGER",   "CARGAR",    "CARICA"    } },
    { "CONTINUE", { "WEITER", "CONTINUER", "CONTINUAR", "CONTINUA"  } },
    { "START",    { NULL,     "COMMENCER", "EMPEZAR",   "INIZIA"    } },
    { "OPTION",   { "OPTIONEN", "OPTIONS", "OPCIONES",  "OPZIONI"   } },
    /* Port-added main-menu row that closes the game. Distinct key from the
     * mixed-case "Exit" below, which is the options screen's BACK button
     * (German "Zur\xFC" "ck") — these must not share a translation. */
    { "EXIT",     { "BEENDEN", "QUITTER",  "SALIR",     "ESCI"      } },
    { "EASY",     { "LEICHT", "FACILE",    "FACIL",     "FACILE"    } },
    { "NORMAL",   { NULL,     NULL,        NULL,        "NORMALE"   } },
    { "HARD",     { "SCHWER", "DIFFICILE", "DIFICIL",   "DIFFICILE" } },

    /* --- Options screens --- */
    { "OPTION_\x01\x01\x01\x01\x01S",
                  { "OPTIONEN", "OPTIONS", "OPCIONES", "OPZIONI" } },
    { "EXTRA_OPTION_\x01\x01\x01\x01\x01S",
                  { "EXTRA-OPTIONEN", "OPTIONS_EXTRA", "OPCIONES_EXTRA", "OPZIONI_EXTRA" } },
    { "Exit",              { "Zur\xFC" "ck",       "Quitter",         "Salir",            "Esci"              } },
    { "Brightness_Level",  { "Helligkeit",         "Luminosit\xE9",   "Brillo",           "Luminosit\xE0"     } },
    { "Controller_Config", { "Controller-Konfig.", "Config._manette", "Config._de_mando", "Config._controller" } },
    { "Vibration",         { NULL,                 NULL,              "Vibraci\xF3n",     "Vibrazione"        } },
    { "Auto_Load",         { "Auto-Laden",         "Chargement_auto", "Carga_autom.",     "Caricam._auto"     } },
    { "Language",          { "Sprache",            "Langue",          "Idioma",           "Lingua"            } },
    { "Sound",             { "Ton",                "Son",             "Sonido",           "Audio"             } },
    { "BGM_Volume",        { "Musiklautst\xE4rke", "Volume_musique",  "Volumen_m\xFAsica", "Volume_musica"    } },
    { "SE_Volume",         { "Effektlautst.",      "Volume_effets",   "Volumen_efectos",  "Volume_effetti"    } },
    { "Voice",             { "Stimmen",            "Voix",            "Voces",            "Voci"              } },
    { "On",                { "Ein",                "Oui",             "S\xED",            "S\xEC"             } },
    { "Off",               { "Aus",                "Non",             "No",               "No"                } },
    { "Stereo",            { NULL,                 "St\xE9r\xE9o",    "Est\xE9reo",       NULL                } },
    { "Monaural",          { "Mono",               "Mono",            "Mono",             "Mono"              } },

    /* --- Extra options --- */
    { "Weapon_Control", { "Waffensteuerung", "Contr\xF4le_arme", "Control_de_arma", "Controllo_arma" } },
    { "Blood_Color",    { "Blutfarbe",       "Couleur_sang",     "Color_de_sangre", "Colore_sangue"  } },
    { "View_Control",   { "Blicksteuerung",  "Contr\xF4le_vue",  "Control_vista",   "Controllo_vista" } },
    { "Retreat_Turn",   { "Kehrtwende",      "Demi-tour",        "Media_vuelta",    "Dietrofront"    } },
    { "\x01W\x01a\x01l\x01k/R\x01\x01u\x01n_\x01\x01\x01\x01" "Co\x01n\x01t\x01ro\x01l",
                        { "Gehen/Rennen",    "Marche/Course",    "Andar/Correr",    "Cammina/Corri"  } },
    { "Auto_Aiming",    { "Auto-Zielen",     "Vis\xE9" "e_auto", "Punter\xED" "a_auto", "Mira_autom." } },
    { "View_Mode",      { "Ansichtsmodus",   "Mode_de_vue",      "Modo_de_vista",   "Modo_visuale"   } },
    { "Bullet_Adjust",  { "Munitionsbonus",  "Bonus_munitions",  "Ajuste_de_balas", "Regola_proiett." } },
    { "Press",          { "Dr\xFC" "cken",   "Presser",          "Pulsar",          "Premi"          } },
    { "Switch",         { "Umschalten",      "Bascule",          "Alternar",        "Alterna"        } },
    { "Normal",         { NULL,              NULL,               NULL,              "Normale"        } },
    { "Green",          { "Gr\xFCn",         "Vert",             "Verde",           "Verde"          } },
    { "Violet",         { "Violett",         NULL,               "Violeta",         "Viola"          } },
    { "Black",          { "Schwarz",         "Noir",             "Negra",           "Nero"           } },
    { "Reverse",        { "Invertiert",      "Invers\xE9",       "Invertido",       "Invertito"      } },
    { "Self_View",      { "Egosicht",        "Vue_subj.",        "Vista_propia",    "Soggettiva"     } },

    /* --- Pause --- */
    { "\x07PAUSE",  { NULL,               NULL,                 "\x07PAUSA",    "\x07PAUSA"    } },
    { "\x07PAUSED", { "\x07PAUSIERT",     "\x07" "EN_PAUSE",    "\x07" "EN_PAUSA", "\x07IN_PAUSA" } },

    /* --- Save dialogs (inventory save + saveload screen) --- */
    { "\x07Is_it_OK_to_save?",
        { "\x07Wirklich_speichern?", "\x07Sauvegarder_?", "\x07\xBFGuardar_partida?", "\x07Salvare?" } },
    { "\x07Yes_____________No",
        { "\x07Ja____________Nein", "\x07Oui____________Non", "\x07S\xED____________No", "\x07S\xEC____________No" } },
    { "\x07Yes__________No",
        { "\x07Ja_________Nein", "\x07Oui_________Non", "\x07S\xED_________No", "\x07S\xEC_________No" } },
    { "NEXT_GAME_MODE",
        { "N\xC4" "CHSTER_MODUS", "MODE_SUIVANT", "SIGUIENTE_MODO", "MODO_SUCCESSIVO" } },
    { "\x07Is_it_OK_to_overwrite?",
        { "\x07Wirklich_\xFC" "berschreiben?", "\x07Vraiment_\xE9" "craser_?", "\x07\xBFSobrescribir?", "\x07Sovrascrivere?" } },
    { "\x07Is_it_OK_to_format?",
        { "\x07Wirklich_formatieren?", "\x07Vraiment_formater_?", "\x07\xBF" "Formatear?", "\x07" "Formattare?" } },

    /* --- Pause menu --- */
    { "SAVE",                            { "SPEICHERN", "SAUVEGARDER", "GUARDAR", "SALVA" } },
    { "QUICK_MENU",                      { "SCHNELLMENÜ", "MENU_RAPIDE", "MENU_RAPIDO", "MENU_RAPIDO" } },
    /* FONT16 only has capital A-acute, A/O/U-diaeresis and E-acute; any other
     * capital accent draws as a mark over '*', so those lose the accent. ES/IT
     * are shortened: the full sentences passed 300 px in capitals. */
    { "RETURN_TO_THE_TITLE_SCREEN?",     { "ZUR\xDC" "CK_ZUM_TITELBILDSCHIRM?", "RETOURNER_A_L'\xC9" "CRAN_TITRE_?", "\xBFVOLVER_AL_TITULO?", "TORNARE_AL_TITOLO?" } },
    { "QUIT_THE_GAME?",                  { "SPIEL_BEENDEN?", "QUITTER_LE_JEU_?", "\xBFSALIR_DEL_JUEGO?", "USCIRE_DAL_GIOCO?" } },
    { "YES",                             { "JA", "OUI", "SI", "SI" } },
    { "NO",                              { "NEIN", "NON", NULL, NULL } },
    /* Shortened where the full sentence passed 300 px: the reason line is FONT16 and never shrinks. */
    { "Cannot_save_during_a_boss_fight", { "Kein_Speichern_im_Bosskampf", "Pas_de_sauvegarde_contre_un_boss", "No_se_puede_guardar_contra_un_jefe", "Impossibile_salvare_contro_un_boss" } },
    { "Cannot_save_in_a_randomizer_run", { "Kein_Speichern_im_Randomizer", "Pas_de_sauvegarde_en_al\xE9" "atoire", "No_se_puede_guardar_en_aleatorio", "Non_si_salva_in_modalit\xE0_casuale" } },

    /* --- Saveload screen chrome + memory card dialogs --- */
    { "FILE", { "DATEI", "FICHIER", "ARCHIVO", NULL   } },
    { "Data", { "Daten", "Fich.",   "Datos",   "Dati" } },
    { "Save", { "Stand", "Sauv.",   "Guard",   "Salv." } },
    { "Time", { "Zeit",  "Temps",   "Hora",    "Ora"  } },
    { "You_need_1_free_block\n__to_create_a_new_file.",
        { "1_freier_Block_wird\n__ben\xF6tigt.",
          "1_bloc_libre_requis\n__pour_cr\xE9" "er_un_fichier.",
          "Se_necesita_1_bloque\n__libre_para_crear.",
          "Serve_1_blocco_libero\n__per_un_nuovo_file." } },
    { "\x07You_\x01\x01removed_\x01\x01the_\x01\x01MEMORY_\x01\x01" "CARD!",
        { "\x07Memory_Card_entfernt!", "\x07" "Carte_m\xE9moire_retir\xE9" "e_!",
          "\x07\xA1Memory_Card_retirada!", "\x07Memory_Card_rimossa!" } },
    { "\x07Now_formatting...",
        { "\x07" "Formatiere...", "\x07" "Formatage...", "\x07" "Formateando...", "\x07" "Formattazione..." } },
    { "\x07Now_saving...",
        { "\x07Speichere...", "\x07Sauvegarde...", "\x07Guardando...", "\x07Salvataggio..." } },
    { "\x07Unable_to_create_a_new_file.",
        { "\x07" "Datei_nicht_erstellbar.", "\x07" "Cr\xE9" "ation_impossible.",
          "\x07No_se_pudo_crear.", "\x07Impossibile_creare." } },
    { "\x07" "Finished_saving.",
        { "\x07Gespeichert.", "\x07Sauvegarde_termin\xE9" "e.", "\x07Guardado_completado.", "\x07Salvataggio_completato." } },
    { "\x07" "Failed_to_save!",
        { "\x07Speichern_fehlgeschlagen!", "\x07" "\xC9" "chec_de_sauvegarde_!",
          "\x07\xA1" "Error_al_guardar!", "\x07Salvataggio_fallito!" } },
    { "\x07The_data_is_not_found!",
        { "\x07Keine_Daten_gefunden!", "\x07" "Donn\xE9" "es_introuvables_!",
          "\x07" "Datos_no_encontrados!", "\x07" "Dati_non_trovati!" } },
    { "\x07The_data_is_damaged!",
        { "\x07" "Daten_besch\xE4" "digt!", "\x07" "Donn\xE9" "es_endommag\xE9" "es_!",
          "\x07" "Datos_da\xF1" "ados!", "\x07" "Dati_danneggiati!" } },
    { "\x07" "Failed_to_load!",
        { "\x07Laden_fehlgeschlagen!", "\x07" "\xC9" "chec_du_chargement_!",
          "\x07\xA1" "Error_al_cargar!", "\x07" "Caricamento_fallito!" } },
    { "\x07" "Finished_loading.",
        { "\x07Geladen.", "\x07" "Chargement_termin\xE9.", "\x07" "Carga_completada.", "\x07" "Caricamento_completato." } },
    { "\x07Now_loading...",
        { "\x07Lade...", "\x07" "Chargement...", "\x07" "Cargando...", "\x07" "Caricamento..." } },

    /* --- Save location names --- */
    { "Anywhere",     { "Irgendwo",      "N'importe_o\xF9", "Donde_sea",     "Ovunque"       } },
    { "Cafe",         { NULL,            "Caf\xE9",         "Caf\xE9",       "Caff\xE8"      } },
    { "Store",        { "Laden",         "Magasin",         "Tienda",        "Negozio"       } },
    { "Infirmary",    { "Krankenzimmer", "Infirmerie",      "Enfermer\xED" "a", "Infermeria" } },
    { "Doghouse",     { "Hundeh\xFCtte", "Niche",           "Caseta",        "Cuccia"        } },
    { "Church",       { "Kirche",        "\xC9" "glise",    "Iglesia",       "Chiesa"        } },
    { "Garage",       { NULL,            NULL,              "Taller",        NULL            } },
    { "Police",       { "Polizei",       NULL,              "Polic\xED" "a", "Polizia"       } },
    { "Reception",    { "Rezeption",     "R\xE9" "ception", "Recepci\xF3n",  NULL            } },
    { "Room_302",     { "Zimmer_302",    "Chambre_302",     "Cuarto_302",    "Stanza_302"    } },
    { "Director's",   { "Direktion",     "Bureau_dir.",     "Direcci\xF3n",  "Direzione"     } },
    { "Jewelry_shop", { "Juwelier",      "Bijouterie",      "Joyer\xED" "a", "Gioielleria"   } },
    { "Pool_hall",    { "Billardsalon",  "Billard",         "Billar",        "Sala_biliardo" } },
    { "Antique_shop", { "Antiquit\xE4ten", "Antiquaire",    "Antig\xFC" "edades", "Antiquario" } },
    { "Theme_park",   { "Freizeitpark",  "Parc",            "Parque",        "Luna_park"     } },
    { "Boat",         { "Boot",          "Bateau",          "Barco",         "Barca"         } },
    { "Bridge",       { "Br\xFC" "cke",  "Pont",            "Puente",        "Ponte"         } },
    { "Lighthouse",   { "Leuchtturm",    "Phare",           "Faro",          "Faro"          } },
    { "Sewer",        { "Kanal",         "\xC9" "gouts",    "Cloaca",        "Fogna"         } },
    { "Nowhere",      { "Nirgendwo",     "Nulle_part",      "Ninguna_parte", "Nessun_luogo"  } },
    { "Child's_room", { "Kinderzimmer",  "Ch._enfant",      "Cuarto_ni\xF1o", "Camera_bimbo" } },
    { "Next_fear",    { "N\xE4" "chste_Angst", "Peur_suivante", "Nuevo_miedo", "Nuova_paura" } },

    /* --- Inventory commands + labels --- */
    { "Use",       { "Benutzen",       "Utiliser",        "Usar",     "Usa"        } },
    { "Equip",     { "Ausr\xFCsten",   "\xC9" "quiper",   "Equipar",  "Equipaggia" } },
    { "Unequip",   { "Ablegen",        "Retirer",         "Quitar",   "Rimuovi"    } },
    { "Reload",    { "Nachladen",      "Recharger",       "Recargar", "Ricarica"   } },
    { "Detail",    { "Details",        "D\xE9" "tails",   "Detalles", "Dettagli"   } },
    { "Look",      { "Ansehen",        "Regarder",        "Mirar",    "Guarda"     } },
    { "Equipment", { "Ausr\xFCstung",  "\xC9" "quipement", "Equipo",  "Dotazione"  } },
    { "Option",    { "Optionen",       "Options",         "Opciones", "Opzioni"    } },
    { "Map",       { "Karte",          "Carte",           "Mapa",     "Mappa"      } },
    { "Command",   { "Befehle",        "Commandes",       "Comandos", "Comandi"    } },
    { "Status",    { "Zustand",        "\xC9" "tat",      "Estado",   "Stato"      } },
    { "Name:",     { NULL,             "Nom_:",           "Nombre:",  "Nome:"      } },

    /* --- PC Options (port-added screens — translated per user request; the
     * value labels shared with retail rows reuse the entries above) --- */
    { "PC_Options",        { "PC-Optionen",        "Options_PC",          "Opciones_PC",        "Opzioni_PC"     } },
    /* The mobile ports retitle the row and the page heading, so the same entry
     * needs its own key or a translated build falls back to English there. */
    { "Android_Options",   { "Android-Optionen",   "Options_Android",     "Opciones_Android",   "Opzioni_Android" } },
    { "iOS_Options",       { "iOS-Optionen",       "Options_iOS",         "Opciones_iOS",       "Opzioni_iOS"    } },
    { "Web_Options",       { "Web-Optionen",       "Options_Web",         "Opciones_Web",       "Opzioni_Web"    } },
    { "Resolution",        { "Aufl\xF6sung",       "R\xE9solution",       "Resoluci\xF3n",      "Risoluzione"    } },
    { "Window_Mode",       { "Fenstermodus",       "Mode_fen\xEAtre",     "Modo_ventana",       "Modo_finestra"  } },
    { "Texture_Filter",    { "Texturfilter",       "Filtre_texture",      "Filtro_textura",     "Filtro_texture" } },
    { "Antialiasing",      { NULL,                 "Anticr\xE9nelage",    "Antialias",          "Antialias"      } },
    { "Post_Process",      { "Nachbearbeitung",    "Post-traitement",     "Postproceso",        "Post-processo"  } },
    { "Tone_Mapping",      { NULL,                 NULL,                  "Mapeo_tonal",        NULL             } },
    /* Graphics page: its value column sits at x=196, so a label has ~132px from
     * x=64 — kept at or under "Texture_Filter", the widest English row there. */
    { "Bullet_Decals",     { "Kugell\xF6" "cher",  "Impacts_balles",      "Marcas_de_bala",     "Fori_proiett."  } },
    { "HD_Font",           { "HD-Schrift",         "Police_HD",           "Fuente_HD",          "Font_HD"        } },
    { "HiRes_Textures",    { "HiRes-Texturen",     "Textures_HiRes",      "Texturas_HiRes",     "Texture_HiRes"  } },
    { "Before_Pack",       { "Vor_Paket",          "Avant_pack",          "Antes_pack",         "Prima_pack"     } },
    { "After_Pack",        { "Nach_Paket",         "Apr\xE8s_pack",   "Tras_pack",          "Dopo_pack"      } },
    { "Config_Mode",       { "Einstellungen",      "R\xE9glages",     "Ajustes",            "Impostazioni"   } },
    { "Simple",            { "Einfach",            NULL,                  NULL,                 "Semplice"       } },
    { "Advanced",          { "Erweitert",          "Avanc\xE9",       "Avanzado",           "Avanzato"       } },
    { "Next_Page",         { "N\xE4" "chste_Seite", "Page_suivante",      "Sig._p\xE1gina",     "Pagina_succ."   } },
    { "Prev_Page",         { "Vorherige_Seite",    "Page_pr\xE9" "c.",    "P\xE1gina_ant.",     "Pagina_prec."   } },
    { "Back",              { "Zur\xFC" "ck",       "Retour",              "Atr\xE1s",           "Indietro"       } },
    { "FPS_Limit",         { NULL,                 "Limite_FPS",          "L\xEDmite_FPS",      "Limite_FPS"     } },
    { "Disable_Culling",   { "Culling_aus",        "Sans_culling",        "Sin_culling",        "No_culling"     } },
    { "Preload_Chunks",    { "Chunks_vorladen",    "Pr\xE9" "chargement", "Precarga",           "Precarica"      } },
    { "PP_Flashlight",     { "PP-Taschenlampe",    "Lampe_PP",            "Linterna_PP",        "Torcia_PP"      } },
    { "PP_Shadows",        { "PP-Schatten",        "Ombres_PP",           "Sombras_PP",         "Ombre_PP"       } },
    { "Beam_Intensity",    { "Lichtst\xE4rke",     "Intensit\xE9",        "Intensidad",         "Intensit\xE0"   } },
    { "Beam_Size",         { "Lichtkegel",         "Taille_faisceau",     "Tama\xF1o_del_haz",  "Ampiezza"       } },
    { "First_Person_FOV",  { "Ego-FOV",            "FOV_1re_pers.",       "FOV_1ra_pers.",      "FOV_1a_pers."   } },
    { "Mouse_Sensitivity", { "Maus-Sensibilit\xE4t", "Sensib._souris",    "Sensib._rat\xF3n",   "Sensib._mouse"  } },
    { "Pad_Sensitivity",   { "Pad-Sensibilit\xE4t", "Sensib._manette",    "Sensib._mando",      "Sensib._pad"    } },
    { "Invert_Mouse_Y",    { "Maus_Y_invert.",     "Inverser_Y_souris",   "Invertir_Y_rat\xF3n", "Inverti_Y_mouse" } },
    { "Invert_Pad_Y",      { "Pad_Y_invert.",      "Inverser_Y_pad",      "Invertir_Y_mando",   "Inverti_Y_pad"  } },
    { "Aim_Assist",        { "Zielhilfe",          "Aide_\xE0_la_vis\xE9" "e", "Ayuda_de_apunt.", "Assist._mira"  } },
    { "Crosshair",         { "Fadenkreuz",         "R\xE9ticule",         "Ret\xED" "cula",     "Mirino"         } },
    { "2D_Controls",       { "2D-Steuerung",       "Contr\xF4les_2D",     "Controles_2D",       "Controlli_2D"   } },
    { "FMV_Movie_Vol",     { "FMV-Lautst\xE4rke",  "Volume_FMV",          "Volumen_FMV",        "Volume_FMV"     } },
    { "Windowed",          { "Fenster",            "Fen\xEAtre",          "Ventana",            "Finestra"       } },
    { "Fullscreen",        { "Vollbild",           "Plein_\xE9" "cran",   "Completa",           "Intero"         } },
    { "Borderless",        { "Randlos",            "Sans_bord",           "Sin_bordes",         "Senza_bordi"    } },
    { "Aspect_Ratio",      { "Seitenverh\xE4ltnis", "Format_image",        "Relaci\xF3n_aspecto",  "Proporzioni"    } },
    { "Match_Screen",      { "Bildschirm",         "Plein_\xE9" "cran",   "Pantalla",           "Schermo"        } },
    { "Bilinear",          { NULL,                 "Bilin\xE9" "aire",    "Bilineal",           "Bilineare"      } },
    { "External",          { "Extern",             "Externe",             "Externa",            "Esterna"        } },
    { "In_Game",           { "Im_Spiel",           "En_jeu",              "En_juego",           "In_gioco"       } },
    { "Both",              { "Beide",              "Les_deux",            "Ambas",              "Entrambe"       } },
    { "Scanlines",         { NULL,                 "Balayage",            "L\xEDneas",          "Scanline"       } },
    { "Vignette",          { NULL,                 NULL,                  "Vi\xF1" "eta",       "Vignetta"       } },
    { "Color_Grade",       { "Farbton",            "\xC9talonnage",       "Color",              "Colore"         } },
    { "Film_Grain",        { "Filmkorn",           "Grain",               "Grano",              "Grana"          } },
    { "Sharpen",           { "Sch\xE4rfen",        "Nettet\xE9",          "Nitidez",            "Nitidezza"      } },
    { "Cinematic",         { "Kino",               "Cin\xE9ma",           "Cine",               "Cinema"         } },
    { "Filmic",            { "Filmisch",           "Filmique",            "F\xEDlmico",         "Filmico"        } },

    /* Rows and values added to PC Options since the block above. Label budgets
     * are the widest English row each page already fits: 15 glyphs on System,
     * 17 on Controls/Camera/HUD. Value budgets: 11 on System, 8 on HUD. */
    { "Flashlight",        { "Taschenlampe",       "Lampe",               "Linterna",           "Torcia"          } },
    { "Fog_Strength",      { "Nebelst\xE4rke",     "Brouillard",          "Intens._niebla",     "Intens._nebbia"  } },
    { "Weather_Rate",      { "Wetter-Takt",        "Fr\xE9q._m\xE9t\xE9o", "Frec._clima",       "Freq._meteo"     } },
    { "Third_Person_FOV",  { "3.-Person-FOV",      "FOV_3e_pers.",        "FOV_3ra_pers.",      "FOV_3a_pers."    } },
    { "OTS_FOV",           { "OTS-FOV",            "FOV_OTS",             "FOV_OTS",            "FOV_OTS"         } },
    { "Aim_Zoom",          { "Ziel-Zoom",          "Zoom_vis\xE9" "e",    "Zoom_apuntar",       "Zoom_mira"       } },
    { "OTS_Aim_Zoom",      { "OTS-Ziel-Zoom",      "Zoom_vis\xE9" "e_OTS", "Zoom_apunt._OTS",   "Zoom_mira_OTS"   } },
    { "OTS_Aim_In_TPS",    { "OTS-Zielen_in_TPS",  "Vis\xE9" "e_OTS_en_TPS", "Apuntar_OTS_TPS", "Mira_OTS_in_TPS" } },
    { "Camera_Collision",  { "Kamerakollision",    "Collision_cam\xE9ra", "Colisi\xF3n_c\xE1mara", "Collisione_cam." } },
    { "Minimap",           { "Minikarte",          "Mini-carte",          "Minimapa",           "Minimappa"       } },
    { "Minimap_Scale",     { "Minikarte_Gr\xF6\xDF" "e", "Taille_mini-carte", "Escala_minimapa", "Scala_minimappa" } },
    { "Minimap_Corner",    { "Minikarte_Ecke",     "Coin_mini-carte",     "Esquina_minimapa",   "Angolo_minimappa" } },
    { "Minimap_Opacity",   { "Minikarte_Deckkr.",  "Opacit\xE9_minicarte", "Opacidad_minimapa", "Opacit\xE0_minimappa" } },
    { "Minimap_Reqs_Map",  { "Nur_mit_Karte",      "Carte_requise",       "Requiere_mapa",      "Serve_la_mappa"  } },
    { "Low_HP_Glow",       { "Warnung_wenig_LP",   "Alerte_PV_bas",       "Aviso_vida_baja",    "Avviso_vita_bassa" } },
    { "Crosshair_Size",    { "Fadenkreuzgr\xF6\xDF" "e", "Taille_r\xE9ticule", "Tama\xF1o_ret\xED" "cula", "Dim._mirino" } },
    { "Text_Size",         { "Textgr\xF6\xDF" "e",  "Taille_du_texte",     "Tama\xF1o_del_texto", "Dim._testo"      } },
    { "Dither",            { NULL,                 "Tramage",             "Tramado",            "Retinatura"      } },
    { "Trilinear",         { NULL,                 "Trilin\xE9" "aire",   "Trilineal",          "Trilineare"      } },
    { "Classic",           { "Klassisch",          "Classique",           "Cl\xE1sico",         "Classico"        } },
    { "C_+_Shadows",       { "K+Schatten",         "C_+_ombres",          "C_+_sombras",        "C_+_ombre"       } },
    { "Modern",            { NULL,                 "Moderne",             "Moderno",            "Moderno"         } },
    { "M_+_Shadows",       { "M+Schatten",         "M_+_ombres",          "M_+_sombras",        "M_+_ombre"       } },
    { "Top_L",             { "Oben_L",             "Haut_G",              "Arr._Izq",           "Alto_S"          } },
    { "Top_R",             { "Oben_R",             "Haut_D",              "Arr._Der",           "Alto_D"          } },
    { "Bottom_L",          { "Unten_L",            "Bas_G",               "Ab._Izq",            "Basso_S"         } },
    { "Bottom_R",          { "Unten_R",            "Bas_D",               "Ab._Der",            "Basso_D"         } },
    { "Square",            { "Quadrat",            "Carr\xE9",            "Cuadrado",           "Quadrato"        } },
    { "Circle",            { "Kreis",              "Cercle",              "C\xEDrculo",         "Cerchio"         } },

    /* --- Inventory screen (Gfx_Inventory_ItemDescriptionDraw); the labels
     * are drawn with a 10-glyph budget. --- */
    { "Can't_use_it_here.",  { "Hier_nicht_nutzbar.", "Inutilisable_ici.", "No_se_puede_usar.", "Non_usabile_qui." } },
    { "Too_dark_to_look_at\n\t\tthe_item_here.",
        { "Zu_dunkel,_um_das\n\t\tDing_anzusehen.",
          "Trop_sombre_pour\n\t\tvoir_l'objet.",
          "Demasiado_oscuro\n\t\tpara_ver_el_objeto.",
          "Troppo_buio_per\n\t\tvedere_l'oggetto." } },
    { "Stock:",            { "Vorrat:",            "Stock_:",             "Reserva:",           "Scorta:"         } },
    { "==On==",            { "==Ein==",            "==Oui==",             "==S\xED==",          "==S\xEC=="       } },
    { "==Off==",           { "==Aus==",            "==Non==",             "==No==",             "==No=="          } },
    { "Fuel:",             { "Benzin:",            "Essence_:",           "Gasolina:",          "Benzina:"        } },

    /* --- Results screen (ranking.c Results_DisplayInfo). Labels start at
     * x=24 and their values are drawn at fixed x, so each stays inside the
     * room before its value: Total_time 13 glyphs, the distances and Items
     * 16, the shot rows (from x=72) 19, the rank 13 (its stars share the
     * line), the Defeated rows 23. --- */
    { "GAME_RESULT",        { "SPIELERGEBNIS",      "R\xC9SULTATS",        "RESULTADOS",         "RISULTATI"          } },
    { "Mode",               { "Modus",              NULL,                  "Modo",               "Modalit\xE0"        } },
    { "Saves",              { "Speicherungen",      "Sauvegardes",         "Partidas_guardadas", "Salvataggi"         } },
    { "Continues",          { "Fortsetzungen",      "Reprises",            "Continuaciones",     "Continue"           } },
    { "Total_time",         { "Gesamtzeit",         "Temps_total",         "Tiempo_total",       "Tempo_totale"       } },
    { "Walking_distance",   { "Strecke_gehend",     "Distance_march\xE9" "e", "Dist._andada",   "Distanza_a_piedi"   } },
    { "Running_distance",   { "Strecke_rennend",    "Distance_courue",     "Dist._corrida",      "Distanza_corsa"     } },
    { "Items",              { "Gegenst\xE4nde",     "Objets",              "Objetos",            "Oggetti"            } },
    { "Game_clear",         { "Durchgespielt",      "Parties_finies",      "Partidas_completadas", "Partite_completate" } },
    { "Ending",             { "Ende",               "Fin",                 "Final",              "Finale"             } },
    { "==Your_rank==",      { "==Rang==",           "==Rang==",            "==Rango==",          "==Grado=="          } },
    { "Defeated_\x01\x01" "enemy_\x01\x01" "by_\x01\x01shooting",
                            { "Gegner_erschossen",  "Ennemis_abattus_(tir)", "Abatidos_a_tiros", "Nemici_uccisi_(sparo)" } },
    { "Defeated_\x01\x01" "enemy_\x01\x01" "by_\x01\x01" "fighting",
                            { "Gegner_im_Nahkampf", "Ennemis_abattus_(m\xEAl\xE9" "e)", "Abatidos_a_golpes", "Nemici_uccisi_(lotta)" } },
    { "Shooting_style",     { "Schie\xDFstil",      "Style_de_tir",        "Estilo_de_tiro",     "Stile_di_tiro"      } },
    { "Short_range_shots",  { "Nahdistanz",         "Courte_port\xE9" "e", "A_corta_distancia",  "Corto_raggio"       } },
    { "Middle_range_shots", { "Mitteldistanz",      "Moyenne_port\xE9" "e", "A_media_distancia", "Medio_raggio"       } },
    { "Long_range_shots",   { "Ferndistanz",        "Longue_port\xE9" "e", "A_larga_distancia",  "Lungo_raggio"       } },
    { "No_aiming_shots",    { "Ohne_Zielen",        "Sans_viser",          "Sin_apuntar",        "Senza_mirare"       } },

    /* --- Paper-map prompts --- */
    { "Too_dark_to_look_at\n\t\tthe_map_here.",
        { "Zu_dunkel,_um_die\n\t\tKarte_zu_lesen.",
          "Trop_sombre_pour\n\t\tlire_la_carte.",
          "Demasiado_oscuro\n\t\tpara_ver_el_mapa.",
          "Troppo_buio_per\n\t\tleggere_la_mappa." } },
    { "I_don't_have_the_map\n\t\tfor_this_place.",
        { "Ich_habe_keine_Karte\n\t\tvon_diesem_Ort.",
          "Je_n'ai_pas_la_carte\n\t\tde_ce_lieu.",
          "No_tengo_el_mapa\n\t\tde_este_lugar.",
          "Non_ho_la_mappa\n\t\tdi_questo_posto." } },

    /* --- Language row values --- */
    { "English",
        { "Englisch", "Anglais", "Ingl\xE9s", "Inglese" } },
    { "German",
        { "Deutsch", "Allemand", "Alem\xE1n", "Tedesco" } },
    { "French",
        { "Franz\xF6sisch", "Fran\xE7" "ais", "Franc\xE9s", "Francese" } },
    { "Spanish",
        { "Spanisch", "Espagnol", "Espa\xF1ol", "Spagnolo" } },
    { "Italian",
        { "Italienisch", "Italien", "Italiano", "Italiano" } },
    { "Japanese",
        { "Japanisch", "Japonais", "Japon\xE9s", "Giapponese" } },
    { "Chinese",
        { "Chinesisch", "Chinois", "Chino", "Cinese" } },

    /* --- Inventory: whether the item can be used here (max ~10) --- */
    { "==Use_OK==",
        { "==Geht==", "==OK==", "==S\xED==", "==S\xEC==" } },
    { "==Use_OK?==",
        { "==Geht?==", "==OK?==", "==S\xED?==", "==S\xEC?==" } },
    { "==Use_NG==",
        { "==Nein==", "==Non==", "==No==", "==No==" } },

    /* The other memory-card messages were already here; this one was not. The
     * leading \x07 is the colour byte every message in that box carries. */
    { "\x07You_removed_the_MEMORY_CARD!",
        { "\x07MEMORY_CARD_entfernt!", "\x07MEMORY_CARD_retir\xE9" "e_!",
          "\x07\xA1MEMORY_CARD_retirada!", "\x07MEMORY_CARD_rimossa!" } },

    /* --- Results screen (a value follows each label) --- */
    { "Defeated_enemy_by_fighting",
        { "Im_Kampf_besiegt", "Vaincus_au_combat", "Vencidos_luchando", "Sconfitti_in_lotta" } },

    /* --- PC Options rows (max ~14..17) --- */
    { "[R]_Reset",
        { "[R]_Zur\xFC" "cksetzen", "[R]_R\xE9init.", "[R]_Reiniciar", "[R]_Ripristina" } },

    /* --- Setting values (max ~11). A technical term keeps its English. --- */
    { "VSync",                           { NULL, NULL, NULL, NULL } },
    { "PGXP",                            { NULL, NULL, NULL, NULL } },
    { "Aniso_2x",                        { NULL, NULL, NULL, NULL } },
    { "Aniso_4x",                        { NULL, NULL, NULL, NULL } },
    { "Aniso_8x",                        { NULL, NULL, NULL, NULL } },
    { "Aniso_16x",                       { NULL, NULL, NULL, NULL } },
    { "CRT",                             { NULL, NULL, NULL, NULL } },
    { "PSX_Retro",                       { NULL, NULL, NULL, NULL } },
    { "Reinhard",                        { NULL, NULL, NULL, NULL } },
    { "ACES",                            { NULL, NULL, NULL, NULL } },
    { "30_Hz",                           { NULL, NULL, NULL, NULL } },
    { "60_Hz",                           { NULL, NULL, NULL, NULL } },

    /* --- Save/load screen (raw literals, not table rows) --- */
    { "\x07________\x01New_save",
        { "\x07______Neu_speichern", "\x07_____Nouvelle_partie", "\x07_____Nueva_partida", "\x07____Nuovo_salvataggio" } },
    { "\x07____Crea\x01t\x01" "e_\x01n\x01" "e\x01w_\x01" "fi\x01le",
        { "\x07____Datei_erstellen", "\x07____Cr\xE9" "er_un_fichier", "\x07____Crear_archivo", "\x07____Crea_file" } },
    { "\x07____Fil\x01" "e_\x01\x01is_\x01\x01" "da\x01ma\x01g\x01" "ed",
        { "\x07____Datei_besch\xE4" "digt", "\x07____Fichier_endommag\xE9", "\x07____Archivo_da\xF1" "ado", "\x07____File_danneggiato" } },
    { "\x07Out_of_blocks",
        { "\x07Keine_Bl\xF6" "cke_frei", "\x07Plus_de_blocs", "\x07Sin_bloques_libres", "\x07" "Blocchi_esauriti" } },
    { "\x07No_data_file",
        { "\x07Keine_Datei", "\x07" "Aucun_fichier", "\x07Sin_archivo", "\x07Nessun_file" } },

    /* --- Save-point name --- */
    { "Bus",
        { "Bus", "Bus", "Autob\xFAs", "Autobus" } },

    /* --- Brightness screen. The trailing spaces are the layout. --- */
    { "BRIGHTNESS_",
        { "HELLIGKEIT_", "LUMINOSITE_", "BRILLO_", "LUMINOSITA_" } },
    { "CONTRAST_____",
        { "KONTRAST_____", "CONTRASTE____", "CONTRASTE____", "CONTRASTO____" } },
    { "SATURATION_",
        { "SATTIGUNG_", "SATURATION_", "SATURACION_", "SATURAZIONE_" } },

    /* --- Controller presets --- */
    { "USER",
        { "BENUTZER", "PERSO", "USUARIO", "UTENTE" } },
    { "TYPE_1",
        { "TYP_1", "TYPE_1", "TIPO_1", "TIPO_1" } },
    { "TYPE_2",
        { "TYP_2", "TYPE_2", "TIPO_2", "TIPO_2" } },
    { "TYPE_3",
        { "TYP_3", "TYPE_3", "TIPO_3", "TIPO_3" } },

    /* --- Title menu ACHIEVEMENTS row, Achievements and Controls screens. The
     * Controls action labels are right-aligned into the 129 px before their
     * colon ("Change_Camera"); wider ones pan through that space. "_Map" is that
     * screen's Map row: bare "Map" is also the PC Options start-map row. --- */
    { "ACHIEVEMENTS",    { "ERRUNGENSCHAFTEN",              "SUCCES",                           "LOGROS",                     "OBIETTIVI"               } },
    { "UNLOCKED",        { "ERREICHT",                      "OBTENU",                           "LOGRADO",                    "OTTENUTO"                } },
    { "LOCKED",          { "GESPERRT",                      "VERROUILLE",                       "BLOQUEADO",                  "BLOCCATO"                } },
    { "Point",           { "Punkt",                         NULL,                               "Punto",                      "Punto"                   } },
    { "Points",          { "Punkte",                        NULL,                               "Puntos",                     "Punti"                   } },
    { "points",          { "Punkte",                        NULL,                               "puntos",                     "punti"                   } },
    { "Gamepad_Icons",   { "Gamepad-Symbole",               "Ic\xF4nes_manette",                "Iconos_del_mando",           "Icone_controller"        } },
    { "Auto",            { NULL,                            NULL,                               "Auto.",                      NULL                      } },
    { "Function",        { "Funktion",                      "Fonction",                         "Funci\xF3n",                 "Funzione"                } },
    { "Keyboard",        { "Tastatur",                      "Clavier",                          "Teclado",                    "Tastiera"                } },
    { "Controller",      { NULL,                            "Manette",                          "Mando",                      NULL                      } },
    { "Reset",           { "Zur\xFC" "cksetzen",            "R\xE9initialiser",                 "Restablecer",                "Ripristina"              } },
    { "Reset_controls?", { "Steuerung_zur\xFC" "cksetzen?", "R\xE9initialiser_les_commandes_?", "\xBFRestablecer_controles?", "Ripristinare_i_comandi?" } },
    { "Yes",             { "Ja",                            "Oui",                              "S\xED",                      "S\xEC"                   } },
    { "No",              { "Nein",                          "Non",                              NULL,                         NULL                      } },
    { "_Map",            { "Karte",                         "Carte",                            "Mapa",                       "Mappa"                   } },
    { "Move_Up",         { "Vorw\xE4rts",                   "Avancer",                          "Avanzar",                    "Avanti"                  } },
    { "Move_Down",       { "R\xFC" "ckw\xE4rts",            "Reculer",                          "Retroceder",                 "Indietro"                } },
    { "Turn_Left",       { "Links_drehen",                  "Gauche",                           "Girar_izq.",                 "Gira_a_sin."             } },
    { "Turn_Right",      { "Rechts_drehen",                 "Droite",                           "Girar_der.",                 "Gira_a_des."             } },
    { "Action_/_Shoot",  { "Aktion/Schuss",                 "Action/Tirer",                     "Acci\xF3n/Disparo",          "Azione/Spara"            } },
    { "Run",             { "Laufen",                        "Courir",                           "Correr",                     "Corri"                   } },
    { "Sidestep_Left",   { "Schritt_links",                 "Pas_\xE0_gauche",                  "Paso_lat._izq.",             "Passo_a_sin."            } },
    { "Sidestep_Right",  { "Schritt_rechts",                "Pas_\xE0_droite",                  "Paso_lat._der.",             "Passo_a_des."            } },
    { "View",            { "Ansicht",                       "Vue",                              "Vista",                      "Visuale"                 } },
    { "Aim",             { "Zielen",                        "Viser",                            "Apuntar",                    "Mira"                    } },
    { "Pause",           { NULL,                            NULL,                               "Pausa",                      "Pausa"                   } },
    { "Inventory",       { "Inventar",                      "Inventaire",                       "Inventario",                 "Inventario"              } },
    { "Cycle_Weapons",   { "Waffe_wechseln",                "Changer_d'arme",                   "Cambiar_arma",               "Cambia_arma"             } },
    { "Quick_Heal",      { "Schnellheilung",                "Soin_rapide",                      "Cura_r\xE1pida",             "Cura_rapida"             } },
    { "Quick_Turn",      { "Schnellwende",                  "Demi-tour",                        "Giro_r\xE1pido",             "Giro_rapido"             } },
    { "Rear_Look",       { "Blick_zur\xFC" "ck",            "Regard_arri\xE8re",                "Mirar_atr\xE1s",             "Guarda_dietro"           } },
    { "Change_Camera",   { "Kamerawechsel",                 "Changer_cam.",                     "Cambio_c\xE1mara",           "Cambia_camera"           } },
    { "Swap_Shoulder",   { "Seitenwechsel",                 "Changer_c\xF4t\xE9",               "Cambio_hombro",              "Cambia_spalla"           } },
    { "Quick_Options",   { "Schnellmen\xFC",                "Menu_rapide",                      "Opc._r\xE1pidas",            "Opzioni_rapide"          } },
    { "Quick_Save",      { "Schnellspeich.",                "Sauv._rapide",                     "Guardado_r\xE1p.",           "Salv._rapido"            } },
    { "Quick_Load",      { "Schnellladen",                  "Charg._rapide",                    "Carga_r\xE1pida",            "Caric._rapido"           } },
};

int g_PcLangMenuVerbatim = 0;

const char* Pc_LangMenuText(const char* str)
{
    int i;
    int col;

    if (str == NULL)
        return str;

    /* NTSC-J serves these from the disc's own overlays — Japanese on a retail
     * disc (which is what retail draws), Chinese on the fan-translated one.
     * Not under a pack: the pack is the language then, and this branch
     * answered first, so every menu stayed English while the story was not. */
    if (g_GameRegion == Region_JPN && !Pc_LangPackActive())
    {
        const char* jp = Pc_JpnMenuText(str);
        return jp ? jp : str;
    }

    /* An Arabic disc likewise: its own UI text where the disc has it, the
     * port's Arabic otherwise, and never a Latin column or pack, which would
     * draw as unrelated letter forms. */
    if (Pc_ArActive())
    {
        const char* ar = Pc_ArMenuText(str);
        return ar ? ar : str;
    }

    /* A Russian fan-translated disc wins over the language setting: its font
     * has no Latin letters left, so English (or German, or Polish) menus are
     * unreadable on it no matter what the config says. */
    if (Pc_RuActive())
    {
        const char* ru = Pc_RuMenuText(str);
        if (ru != NULL)
            return ru;
    }

    /* PC-side pack language (Polish): menu strings come from the pack, keyed
     * by this same US literal. A key the pack lacks keeps English. */
    if (Pc_LangPackActive())
    {
        const char* tr = Pc_LangPackMenu(str);

        if (tr != NULL)
            return tr;
        tr = Pc_JpnUiText(str);
        if (tr != NULL)
            return tr;
        /* Not in the pack: a de/fr/es/it pack still has a column below. */
    }

    /* EUR discs always; USA only when a fan-translated disc is active (its
     * story/item text comes from the disc, these tables cover the menus the
     * patch can't reach — the port renders menus from compiled strings). And
     * any disc for a pack with a column, which is the same language. */
    col = Pc_LangPalColumn();
    if (col < 0 ||
        !(g_GameRegion == Region_EUR || Pc_LangPackActive() ||
          (g_GameRegion == Region_USA && Pc_FanTextActive())))
    {
        return str;
    }

    for (i = 0; i < (int)(sizeof(s_MenuTr) / sizeof(s_MenuTr[0])); i++)
    {
        if (s_MenuTr[i].us[0] == str[0] && strcmp(s_MenuTr[i].us, str) == 0)
        {
            return s_MenuTr[i].tr[col] ? s_MenuTr[i].tr[col] : str;
        }
    }

    return str;
}

/* Pixel width of a (single-line prefix of a) menu string, for the centered
 * title/difficulty entries whose US x-offsets are hardcoded constants. */
/* The glyph budget Gfx_StringDraw spends on `str`. That drawer stops on a
 * COUNT, never on the terminator, and only glyph-emitting bytes count: spaces
 * and control bytes pass for free and a Shift-JIS pair is one. Retail passes
 * fixed counts for its fixed strings; a string whose length nobody fixed, such
 * as a language pack's own menu label, has to be counted the same way or it is
 * cut (10 drew "PAL Englis" and "Russki (al") or, over-counted, read past its
 * end. Counted on the translated form, which is what the drawer walks. */
int Pc_LangMenuGlyphCount(const char* str)
{
    const unsigned char* p = (const unsigned char*)Pc_LangMenuText(str);
    int                  n = 0;

    for (; *p != 0; p++)
    {
        if (*p == '_' || *p < GLYPH_TABLE_ASCII_OFFSET)
            continue;
        if (Pc_LangSjisActive() && Pc_KanjiIsLead(*p) && p[1] != 0)
            p++;
        n++;
    }
    return n;
}

int Pc_LangMenuTextWidth(const char* str)
{
    int         width = 0;
    s_GlyphEmit emits[2];
    int         count;
    int         k;
    unsigned char c;

    for (; *str != '\0'; str++)
    {
        c = (unsigned char)*str;

        if (c == '\n')
            break;
        if (c == '_')
        {
            width += FONT_12X16_SPACE_SIZE;
            continue;
        }
        if (c == '\v' && !Pc_ArRtl())
        {
            width += 10;
            continue;
        }
        if (c == '\x01')
        {
            width -= 1;
            continue;
        }
        if (c < 0x08)
            continue; /* color codes */

        /* NTSC-J draws SJIS pairs as one 12px kanji cell (Gfx_StringDraw), so
         * measuring their bytes separately would roughly double the width. */
        if (Pc_LangSjisActive() && Pc_KanjiIsLead(c) && str[1] != '\0')
        {
            width += FONT_12X16_GLYPH_SIZE_X;
            str++;
            continue;
        }

        if (Pc_ArRtl())
        {
        }
        else if (c == '!')
            c = '\\';
        else if (c == '&')
            c = '^';

        /* Same range as the drawer (see Gfx_StringDraw): the EUR atlas has cells
         * past the US strip's 'z', so measuring must not stop there either. */
        if (c >= GLYPH_TABLE_ASCII_OFFSET)
        {
            count = Font_MapChar(c, emits);
            for (k = 0; k < count; k++)
            {
                width += emits[k].advance;
            }
        }
    }

    return width;
}

/* Which column of the compiled de/fr/es/it tables this language reads.
 *
 * Those tables were written for the PAL disc, where German is language 1. The
 * PACK called "de" is the same language and wants the same menus, overlays and
 * prompts -- it carries the story and the items, and nothing else -- so it maps
 * to the same column rather than falling back to English on a US disc. Packs
 * with no column (Polish, Russian, Japanese, Chinese) carry their own and are
 * unaffected. Returns -1 when there is no column to read. */
int Pc_LangPalColumn(void)
{
    int lang = g_PcConfig.language;
    int i;

    if (lang >= 1 && lang < LANG_PACK_FIRST && lang != LANG_EN_US)
        return lang - 1;

    if (Pc_LangPackActive())
    {
        const char* code = Pc_LangIdForSlot(lang);

        for (i = 1; i < LANG_PACK_FIRST; i++)
        {
            if (i != LANG_EN_US && strcmp(code, s_LangIds[i]) == 0)
                return i - 1;
        }
    }
    return -1;
}

const char* Pc_LangMenuPal(const char* us, int lang)
{
    int i;

    /* `lang` 1..4 is the retail numbering; a pack passes -1 and the column is
     * resolved from its code instead. */
    int col = (lang >= 1 && lang <= 4) ? (lang - 1) : Pc_LangPalColumn();

    if (us == NULL || col < 0)
        return NULL;

    for (i = 0; i < (int)(sizeof(s_MenuTr) / sizeof(s_MenuTr[0])); i++)
    {
        if (s_MenuTr[i].us[0] == us[0] && strcmp(s_MenuTr[i].us, us) == 0)
            return s_MenuTr[i].tr[col];
    }
    return NULL;
}
