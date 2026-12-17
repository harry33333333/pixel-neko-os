/*
 * Pixel Neko OS — Trimmed FreeType 2 module registry (FTL).
 * Only TrueType + SFNT + Smooth AA/LCD + Auto-fitter are enabled.
 */

FT_USE_MODULE( FT_Module_Class, autofit_module_class )
FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
FT_USE_MODULE( FT_Renderer_Class, ft_smooth_renderer_class )

/* EOF */
